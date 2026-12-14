#define _POSIX_C_SOURCE 200809L
#include "tempo/broker.h"
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "wait.h"
typedef struct {
    uint32_t endpoint, max_payload;
    uint64_t max_queued;
    tempo_broker_peer_role_t role;
    tempo_wire_peer_t *wire;
    tempo_wire_frame_t *held;
    bool expected_eof,eof;
} broker_peer;
typedef struct { uint32_t destination,peer; } broker_route;
struct tempo_broker {
    tempo_broker_config_t cfg;
    broker_peer *peers;
    broker_route *routes;
    uint32_t n_peers,n_routes,parent,coordinator,cursor;
    bool started,stopping;
    int failure;
    char error[512];
    tempo_broker_stats_t stats;
};
static int fail(tempo_broker_t *b,int rc,const char *format,...)
{
    if (!b->failure) {
        b->failure=rc; va_list ap; va_start(ap,format); vsnprintf(b->error,sizeof(b->error),format,ap); va_end(ap);
    }
    return b->failure;
}
tempo_broker_t *tempo_broker_new(const tempo_broker_config_t *cfg)
{
    if (!cfg || cfg->abi_version!=TEMPO_ABI_V2 || cfg->struct_size!=sizeof(*cfg) || !cfg->epoch || cfg->id==cfg->authority ||
        !cfg->max_peers || cfg->max_peers>65536 || !cfg->max_routes || cfg->max_routes>1048576) return NULL;
    tempo_broker_t *b=calloc(1,sizeof(*b)); if (!b) return NULL;
    b->cfg=*cfg; b->parent=b->coordinator=TEMPO_ID_ANY;
    b->peers=calloc(cfg->max_peers,sizeof(*b->peers)); b->routes=calloc(cfg->max_routes,sizeof(*b->routes));
    if (!b->peers || !b->routes) { tempo_broker_free(b); return NULL; } return b;
}
void tempo_broker_free(tempo_broker_t *b)
{
    if (!b) return;
    for (uint32_t i=0;i<b->n_peers;i++) { tempo_wire_frame_free(b->peers[i].held); tempo_wire_peer_free(b->peers[i].wire); }
    free(b->peers); free(b->routes); free(b);
}
int tempo_broker_add_peer(tempo_broker_t *b,uint32_t endpoint,tempo_broker_peer_role_t role,const tempo_wire_peer_config_t *cfg,uint32_t *index)
{
    if (!b || !cfg || !index || endpoint==b->cfg.id || role<TEMPO_BROKER_PARENT || role>TEMPO_BROKER_COORDINATOR) return TEMPO_ERR_INVALID_ARG;
    if (b->failure) return b->failure;
    if (b->started) return TEMPO_ERR_STATE;
    if (b->n_peers==b->cfg.max_peers) return TEMPO_ERR_OVERFLOW;
    if ((role==TEMPO_BROKER_PARENT && (b->parent!=TEMPO_ID_ANY || b->coordinator!=TEMPO_ID_ANY)) ||
        (role==TEMPO_BROKER_COORDINATOR && (b->coordinator!=TEMPO_ID_ANY || b->parent!=TEMPO_ID_ANY || endpoint!=b->cfg.authority))) return TEMPO_ERR_CONFIG;
    for (uint32_t i=0;i<b->n_peers;i++) if (b->peers[i].endpoint==endpoint) return TEMPO_ERR_DUPLICATE;
    tempo_wire_peer_t *wire=NULL; int rc=tempo_wire_peer_new(cfg,&wire); if (rc<0) return rc;
    *index=b->n_peers; b->peers[b->n_peers++]=(broker_peer){.endpoint=endpoint,.role=role,.wire=wire,.max_payload=cfg->max_payload,.max_queued=cfg->max_queued_bytes};
    if (role==TEMPO_BROKER_PARENT) b->parent=*index;
    if (role==TEMPO_BROKER_COORDINATOR) b->coordinator=*index;
    return TEMPO_OK;
}
int tempo_broker_add_route(tempo_broker_t *b,uint32_t destination,uint32_t peer)
{
    if (!b || destination==b->cfg.id || peer>=b->n_peers) return TEMPO_ERR_INVALID_ARG;
    if (b->failure) return b->failure;
    if (b->started) return TEMPO_ERR_STATE;
    if (b->n_routes==b->cfg.max_routes) return TEMPO_ERR_OVERFLOW;
    for (uint32_t i=0;i<b->n_routes;i++) if (b->routes[i].destination==destination) return TEMPO_ERR_DUPLICATE;
    b->routes[b->n_routes++]=(broker_route){destination,peer}; return TEMPO_OK;
}
static int compare(const void *a,const void *b)
{
    uint32_t x=((const broker_route *)a)->destination,y=((const broker_route *)b)->destination; return x<y?-1:x>y;
}
static uint32_t explicit_route(const tempo_broker_t *b,uint32_t destination)
{
    uint32_t low=0,high=b->n_routes;
    while (low<high) { uint32_t mid=low+(high-low)/2; if (b->routes[mid].destination<destination) low=mid+1; else high=mid; }
    return low<b->n_routes && b->routes[low].destination==destination?b->routes[low].peer:TEMPO_ID_ANY;
}
static uint32_t route(const tempo_broker_t *b,uint32_t destination)
{
    uint32_t found=explicit_route(b,destination); return found==TEMPO_ID_ANY?b->parent:found;
}
int tempo_broker_start(tempo_broker_t *b)
{
    if (!b) return TEMPO_ERR_INVALID_ARG;
    if (b->failure) return b->failure;
    if (b->started) return TEMPO_ERR_STATE;
    if (!b->n_peers || (b->parent==TEMPO_ID_ANY && b->coordinator==TEMPO_ID_ANY)) return fail(b,TEMPO_ERR_CONFIG,"broker %u: no parent/coordinator",b->cfg.id);
    qsort(b->routes,b->n_routes,sizeof(*b->routes),compare);
    for (uint32_t i=0;i<b->n_peers;i++) {
        if (explicit_route(b,b->peers[i].endpoint)!=i) return fail(b,TEMPO_ERR_CONFIG,"broker %u: missing own-endpoint route for peer %u",b->cfg.id,b->peers[i].endpoint);
    }
    uint32_t authority=route(b,b->cfg.authority);
    if (authority!=(b->parent==TEMPO_ID_ANY?b->coordinator:b->parent)) return fail(b,TEMPO_ERR_CONFIG,"broker %u: authority route must lead to parent/coordinator",b->cfg.id);
    b->started=true; return TEMPO_OK;
}
static bool drained(const tempo_broker_t *b)
{
    for (uint32_t i=0;i<b->n_peers;i++) if (b->peers[i].held || tempo_wire_queued_bytes(b->peers[i].wire)) return false;
    return true;
}
static int forward(tempo_broker_t *b,uint32_t incoming)
{
    broker_peer *p=&b->peers[incoming]; const tempo_wire_message_t *m=tempo_wire_message(p->held);
    if (m->epoch<b->cfg.epoch) { b->stats.stale++; goto consume; }
    if (m->epoch!=b->cfg.epoch) return fail(b,TEMPO_ERR_STATE,"broker %u: endpoint %u future epoch %llu while routing sequence %llu",b->cfg.id,p->endpoint,(unsigned long long)m->epoch,(unsigned long long)m->sequence);
    if ((p->role==TEMPO_BROKER_WORKER && (m->origin!=p->endpoint || m->source!=p->endpoint)) ||
        (p->role==TEMPO_BROKER_CHILD && route(b,m->origin)!=incoming))
        return fail(b,TEMPO_ERR_STATE,"broker %u: endpoint %u does not own origin %u",b->cfg.id,p->endpoint,m->origin);
    if ((p->role==TEMPO_BROKER_WORKER || p->role==TEMPO_BROKER_CHILD) && m->destination!=b->cfg.authority)
        return fail(b,TEMPO_ERR_STATE,"broker %u: endpoint %u must route every upstream frame through authority %u",b->cfg.id,p->endpoint,b->cfg.authority);
    if (m->destination==b->cfg.id) {
        if (m->type!=TEMPO_WIRE_SHUTDOWN || m->source!=b->cfg.authority || m->origin!=b->cfg.authority || m->payload_size ||
            incoming!=(b->parent==TEMPO_ID_ANY?b->coordinator:b->parent))
            return fail(b,TEMPO_ERR_STATE,"broker %u: invalid local control from endpoint %u",b->cfg.id,p->endpoint);
        b->stopping=true; b->stats.shutdowns++; goto consume;
    }
    uint32_t next=route(b,m->destination);
    if (next==TEMPO_ID_ANY || next==incoming) return fail(b,TEMPO_ERR_NOT_FOUND,"broker %u: endpoint %u destination %u has no forward route (or reflects to sender)",b->cfg.id,p->endpoint,m->destination);
    broker_peer *destination=&b->peers[next];
    if (destination->eof) return fail(b,TEMPO_ERR_IO,"broker %u: forwarding sequence %llu to closed endpoint %u",b->cfg.id,(unsigned long long)m->sequence,destination->endpoint);
    size_t frame_size=0; tempo_wire_bytes(p->held,&frame_size);
    if (m->payload_size>destination->max_payload || frame_size>destination->max_queued)
        return fail(b,TEMPO_ERR_OVERFLOW,"broker %u: frame cannot fit endpoint %u payload/queue limit",b->cfg.id,destination->endpoint);
    bool shutdown=m->type==TEMPO_WIRE_SHUTDOWN && m->source==b->cfg.authority && m->origin==b->cfg.authority && m->destination==destination->endpoint && !m->payload_size;
    int rc=tempo_wire_send(destination->wire,p->held);
    if (rc==TEMPO_ERR_OVERFLOW) return TEMPO_WAITING;
    if (rc<0) return fail(b,rc,"broker %u: forwarding to endpoint %u: %s",b->cfg.id,destination->endpoint,tempo_wire_peer_error(destination->wire));
    if (shutdown) destination->expected_eof=true;
    p->held=NULL; b->stats.held_frames--; b->stats.forwarded++; return TEMPO_PROGRESSED;
consume:
    tempo_wire_frame_free(p->held); p->held=NULL; b->stats.held_frames--; return TEMPO_PROGRESSED;
}
int tempo_broker_progress(tempo_broker_t *b,uint32_t units,size_t bytes)
{
    if (!b || !units || !bytes) return TEMPO_ERR_INVALID_ARG;
    if (b->failure) return b->failure;
    if (!b->started) return TEMPO_ERR_STATE;
    if (b->stopping && drained(b)) return TEMPO_COMPLETE;
    bool moved=false;
    for (uint32_t unit=0;unit<units;unit++) {
        uint32_t index=b->cursor; b->cursor=(b->cursor+1)%b->n_peers; broker_peer *p=&b->peers[index];
        uint64_t before=tempo_wire_queued_bytes(p->wire);
        int rc=tempo_wire_flush(p->wire,bytes);
        if (rc<0) return fail(b,rc,"broker %u: flushing endpoint %u: %s",b->cfg.id,p->endpoint,tempo_wire_peer_error(p->wire));
        moved|=rc==TEMPO_PROGRESSED || before!=tempo_wire_queued_bytes(p->wire);
        if (!p->held && !p->eof && !b->stopping) {
            rc=tempo_wire_receive(p->wire,bytes,&p->held);
            if (rc<0) return fail(b,rc,"broker %u: receiving endpoint %u: %s",b->cfg.id,p->endpoint,tempo_wire_peer_error(p->wire));
            if (rc==TEMPO_COMPLETE) {
                if (!p->expected_eof) return fail(b,TEMPO_ERR_IO,"broker %u: endpoint %u exited while awaiting run traffic/shutdown",b->cfg.id,p->endpoint);
                p->eof=true; moved=true;
            }
            if (p->held) { b->stats.received++; b->stats.held_frames++; if (b->stats.held_frames>b->stats.peak_held_frames) b->stats.peak_held_frames=b->stats.held_frames; }
        }
        if (p->held) { rc=forward(b,index); if (rc<0) return rc; moved|=rc==TEMPO_PROGRESSED; }
        if (b->stopping && drained(b)) return TEMPO_COMPLETE;
    }
    return moved?TEMPO_PROGRESSED:TEMPO_WAITING;
}
tempo_broker_stats_t tempo_broker_statistics(const tempo_broker_t *b) { return b?b->stats:(tempo_broker_stats_t){0}; }
const char *tempo_broker_error(const tempo_broker_t *b) { return b?b->error:"invalid broker"; }

int tempo_broker_run(tempo_broker_t *endpoint,uint32_t work_budget,size_t byte_budget,uint32_t idle_timeout_ms)
{
    if (!endpoint || !work_budget || !byte_budget || !idle_timeout_ms || idle_timeout_ms>3600000)
        return TEMPO_ERR_INVALID_ARG;
    uint64_t last=transport_wall_ms();
    for (;;) {
        int rc=tempo_broker_progress(endpoint,work_budget,byte_budget);
        if (rc<0 || rc==TEMPO_COMPLETE) return rc;
        uint64_t now=transport_wall_ms();
        if (now==UINT64_MAX || last==UINT64_MAX || now<last)
            return fail(endpoint,TEMPO_ERR_IO,"broker %u native loop: idle timeout/host clock failure",endpoint->cfg.id);
        if (rc==TEMPO_PROGRESSED) last=now;
        else {
            if (now-last>=idle_timeout_ms) return fail(endpoint,TEMPO_ERR_IO,"broker %u native loop: idle timeout/host clock failure",endpoint->cfg.id);
            transport_pause();
        }
    }
}
