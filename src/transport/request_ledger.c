#include "tempo/request_ledger.h"
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
typedef struct { tempo_wire_frame_t *frame; bool registered; } receipt;
struct tempo_request_ledger {
    tempo_request_ledger_config_t cfg;
    tempo_stream_t *stream;
    receipt *records;
    uint32_t count;
    uint64_t bytes,retired,report_coverage,report_sequence,request_sequence,latest_effect_sequence;
    tempo_time_request_t request;
    tempo_time_grant_t grant;
    tempo_step_result_t result;
    tempo_tag_t start,latest_production;
    bool authorized,reported,accepted,has_effect;
    int failure;
    char error[384];
};
static int fail(tempo_request_ledger_t *l,int status,const char *format,...)
{
    if (!l->failure) {
        l->failure=status; int used=snprintf(l->error,sizeof(l->error),"worker %u request %llu: ",l->cfg.worker,(unsigned long long)l->request.request_id);
        va_list ap; va_start(ap,format); vsnprintf(l->error+(size_t)used,sizeof(l->error)-(size_t)used,format,ap); va_end(ap);
    }
    return l->failure;
}
tempo_request_ledger_t *tempo_request_ledger_new(const tempo_request_ledger_config_t *cfg)
{
    if (!cfg || cfg->abi_version!=TEMPO_ABI_V2 || cfg->struct_size!=sizeof(*cfg) || !cfg->epoch || cfg->worker==cfg->authority ||
        !cfg->receive_window || cfg->receive_window>1048576 || !cfg->max_records || cfg->max_records>1048576 || cfg->max_bytes<64) return NULL;
    tempo_request_ledger_t *l=calloc(1,sizeof(*l)); if (!l) return NULL;
    l->cfg=*cfg; l->stream=tempo_stream_new(cfg->epoch,cfg->worker,cfg->receive_window);
    l->records=calloc(cfg->max_records,sizeof(*l->records));
    if (!l->stream || !l->records) { tempo_request_ledger_free(l); return NULL; } return l;
}
void tempo_request_ledger_free(tempo_request_ledger_t *l)
{
    if (!l) return;
    for (uint32_t i=0;i<l->count;i++) tempo_wire_frame_free(l->records[i].frame);
    tempo_stream_free(l->stream); free(l->records); free(l);
}
static receipt *find(tempo_request_ledger_t *l,uint64_t sequence)
{
    uint32_t low=0,high=l->count;
    while (low<high) { uint32_t mid=low+(high-low)/2; if (tempo_wire_message(l->records[mid].frame)->sequence<sequence) low=mid+1; else high=mid; }
    return low<l->count && tempo_wire_message(l->records[low].frame)->sequence==sequence?&l->records[low]:NULL;
}
static int inspect(tempo_request_ledger_t *l,const tempo_wire_frame_t *frame,tempo_wire_type_t type,receipt **existing)
{
    *existing=NULL; if (!l || !frame) return TEMPO_ERR_INVALID_ARG;
    if (l->failure) return l->failure;
    const tempo_wire_message_t *m=tempo_wire_message(frame);
    if (m->epoch<l->cfg.epoch) return TEMPO_COORD_STALE;
    if (m->epoch!=l->cfg.epoch || m->source!=l->cfg.worker || m->origin!=l->cfg.worker || m->destination!=l->cfg.authority)
        return fail(l,TEMPO_ERR_STATE,"wrong epoch or routing origin/destination");
    if (m->type!=type) return fail(l,TEMPO_ERR_TYPE_MISMATCH,"unexpected message category %u",m->type);
    if (m->sequence<=l->retired) return TEMPO_COORD_DUPLICATE;
    *existing=find(l,m->sequence);
    if (*existing) {
        size_t a,b; const uint8_t *x=tempo_wire_bytes(frame,&a),*y=tempo_wire_bytes((*existing)->frame,&b);
        if (a!=b || memcmp(x,y,a)) return fail(l,TEMPO_ERR_STATE,"conflicting duplicate frame sequence %llu",(unsigned long long)m->sequence);
        return (*existing)->registered?TEMPO_COORD_DUPLICATE:TEMPO_OK;
    }
    int rc=tempo_stream_seen(l->stream,m->epoch,m->sequence);
    if (rc!=TEMPO_OK) return fail(l,rc<0?rc:TEMPO_ERR_STATE,"sequence %llu exceeds receive window or missing retained receipt",(unsigned long long)m->sequence);
    return TEMPO_OK;
}
static int retain(tempo_request_ledger_t *l,const tempo_wire_frame_t *frame,receipt **out)
{
    size_t size; tempo_wire_bytes(frame,&size);
    if (l->count==l->cfg.max_records || size>l->cfg.max_bytes-l->bytes) return fail(l,TEMPO_ERR_OVERFLOW,"receipt budget exhausted; transport retirement required");
    tempo_wire_frame_t *copy=NULL; int rc=tempo_wire_encode(tempo_wire_message(frame),TEMPO_WIRE_MAX_PAYLOAD,&copy);
    if (rc<0) return fail(l,rc,"cannot retain protocol receipt");
    uint64_t sequence=tempo_wire_message(frame)->sequence; uint32_t pos=l->count;
    while (pos && tempo_wire_message(l->records[pos-1].frame)->sequence>sequence) { l->records[pos]=l->records[pos-1]; pos--; }
    l->records[pos]=(receipt){.frame=copy}; l->count++; l->bytes+=size; *out=&l->records[pos]; return TEMPO_OK;
}
static int registered(tempo_request_ledger_t *l,receipt *r)
{
    const tempo_wire_message_t *m=tempo_wire_message(r->frame);
    int rc=tempo_stream_receive(l->stream,m->epoch,m->sequence);
    if (rc!=TEMPO_OK) return fail(l,rc<0?rc:TEMPO_ERR_STATE,"receipt registration sequence mismatch");
    r->registered=true; return TEMPO_OK;
}
int tempo_request_ledger_probe(tempo_request_ledger_t *l,const tempo_wire_frame_t *frame)
{
    const tempo_wire_message_t *m=tempo_wire_message(frame); if (!m) return TEMPO_ERR_INVALID_ARG;
    receipt *r; return inspect(l,frame,m->type,&r);
}
int tempo_request_ledger_account(tempo_request_ledger_t *l,const tempo_wire_frame_t *frame)
{
    const tempo_wire_message_t *m=tempo_wire_message(frame); if (!m) return TEMPO_ERR_INVALID_ARG;
    receipt *r; int rc=inspect(l,frame,m->type,&r); if (rc!=TEMPO_OK) return rc;
    if (m->type==TEMPO_WIRE_TIME_REQUEST || m->type==TEMPO_WIRE_REACHED ||
        ((m->type==TEMPO_WIRE_EVENT || m->type==TEMPO_WIRE_OUTPUT_BATCH) && l->authorized && !l->accepted))
        return fail(l,TEMPO_ERR_STATE,"advance traffic requires dedicated ledger validation");
    if (!r && (rc=retain(l,frame,&r))<0) return rc;
    return registered(l,r);
}
int tempo_request_ledger_request(tempo_request_ledger_t *l,const tempo_wire_frame_t *frame)
{
    receipt *r; int rc=inspect(l,frame,TEMPO_WIRE_TIME_REQUEST,&r); if (rc!=TEMPO_OK) return rc;
    tempo_time_request_t request; rc=tempo_wire_unpack_request(frame,&request); if (rc<0) return fail(l,rc,"malformed time request");
    bool stale=request.request_id<l->request.request_id,duplicate=request.request_id==l->request.request_id;
    if (duplicate && tempo_tag_cmp(request.desired,l->request.desired)) return fail(l,TEMPO_ERR_STATE,"same request ID changed desired boundary");
    if (!stale && !duplicate && l->request.request_id && !l->accepted) return fail(l,TEMPO_ERR_STATE,"new request before previous completion acceptance");
    if (!stale && !duplicate && tempo_wire_message(frame)->sequence<=l->report_sequence)
        return fail(l,TEMPO_ERR_STATE,"new request precedes previous completion sequence");
    if (!r && (rc=retain(l,frame,&r))<0) return rc;
    if ((rc=registered(l,r))<0) return rc;
    if (stale) return TEMPO_COORD_STALE;
    if (duplicate) return TEMPO_COORD_DUPLICATE;
    l->request_sequence=tempo_wire_message(frame)->sequence; l->latest_effect_sequence=0;
    l->request=request; l->authorized=l->reported=l->accepted=l->has_effect=false;
    memset(&l->grant,0,sizeof(l->grant)); memset(&l->result,0,sizeof(l->result));
    l->report_coverage=l->report_sequence=0; return TEMPO_OK;
}
int tempo_request_ledger_pending(const tempo_request_ledger_t *l,tempo_time_request_t *out)
{
    if (!l || !out) return TEMPO_ERR_INVALID_ARG;
    memset(out,0,sizeof(*out)); if (l->failure) return l->failure;
    if (!l->request.request_id || l->accepted || tempo_stream_prefix(l->stream)<l->request_sequence) return TEMPO_WAITING;
    *out=l->request; return TEMPO_OK;
}
int tempo_request_ledger_authorize(tempo_request_ledger_t *l,tempo_tag_t start,const tempo_time_grant_t *g)
{
    if (!l || !g) return TEMPO_ERR_INVALID_ARG;
    if (l->failure) return l->failure;
    if (g->request_id<l->request.request_id) return TEMPO_COORD_STALE;
    if (!l->request.request_id || g->request_id!=l->request.request_id || start.time==TEMPO_TIME_NEVER || g->allowed.time==TEMPO_TIME_NEVER ||
        tempo_tag_cmp(start,g->allowed)>0 || tempo_tag_cmp(g->allowed,l->request.desired)>0 || g->phase>TEMPO_CLOSED_BOUNDARY || g->phase<TEMPO_PRE_EVENT)
        return fail(l,TEMPO_ERR_STATE,"authorization does not match pending request/start boundary");
    if (tempo_stream_prefix(l->stream)<l->request_sequence) return TEMPO_WAITING;
    if (g->provisional) return fail(l,TEMPO_ERR_UNSUPPORTED,"distributed optimistic authorization unavailable");
    if (l->authorized) {
        if (tempo_tag_cmp(l->start,start) || tempo_tag_cmp(g->allowed,l->grant.allowed) || g->phase!=l->grant.phase)
            return fail(l,TEMPO_ERR_STATE,"attempt to replace issued grant");
        return TEMPO_COORD_DUPLICATE;
    }
    l->start=start; l->grant=*g; l->authorized=true; return TEMPO_OK;
}
int tempo_request_ledger_prepare_effect(tempo_request_ledger_t *l,const tempo_wire_frame_t *frame,tempo_message_t *out)
{
    if (!out) return TEMPO_ERR_INVALID_ARG;
    memset(out,0,sizeof(*out)); receipt *r; int rc=inspect(l,frame,TEMPO_WIRE_EVENT,&r); if (rc!=TEMPO_OK) return rc;
    const tempo_wire_message_t *m=tempo_wire_message(frame); tempo_message_t e;
    rc=tempo_wire_unpack_event(frame,&e); if (rc<0) return fail(l,rc,"malformed effect");
    if (!l->authorized || l->accepted || m->request_id!=l->request.request_id || m->sequence<=l->request_sequence ||
        tempo_tag_cmp(e.production,l->start)<0 || tempo_tag_cmp(e.production,l->grant.allowed)>0 ||
        (l->reported && (m->sequence>l->report_coverage || tempo_tag_cmp(e.production,l->result.reached)>0)))
        return fail(l,TEMPO_ERR_PARTICIPANT,"effect outside outstanding request/grant/reached boundary");
    if (!r && (rc=retain(l,frame,&r))<0) return rc;
    if (!l->has_effect || tempo_tag_cmp(e.production,l->latest_production)>0) l->latest_production=e.production;
    if (m->sequence>l->latest_effect_sequence) l->latest_effect_sequence=m->sequence;
    l->has_effect=true;
    return tempo_wire_unpack_event(r->frame,out);
}
int tempo_request_ledger_prepare_outputs(tempo_request_ledger_t *l,const tempo_wire_frame_t *frame,
                                          uint32_t maximum,tempo_wire_effects_t **out)
{
    if (!out) return TEMPO_ERR_INVALID_ARG;
    *out=NULL; receipt *r; int rc=inspect(l,frame,TEMPO_WIRE_OUTPUT_BATCH,&r); if (rc!=TEMPO_OK) return rc;
    const tempo_wire_message_t *m=tempo_wire_message(frame);
    if (!l->authorized || l->accepted || m->request_id!=l->request.request_id || m->sequence<=l->request_sequence ||
        (l->reported && m->sequence>l->report_coverage))
        return fail(l,TEMPO_ERR_PARTICIPANT,"output batch outside outstanding request/completion coverage");
    tempo_wire_effects_t *batch=NULL;
    rc=tempo_wire_unpack_effects(frame,maximum,&batch); if (rc<0) return fail(l,rc,"malformed or oversized output batch");
    tempo_tag_t latest=l->latest_production; bool has_effect=l->has_effect;
    for (uint32_t i=0;i<tempo_wire_effects_count(batch);i++) {
        tempo_worker_effect_t e; rc=tempo_wire_effect_at(batch,i,&e);
        if (rc<0 || tempo_tag_cmp(e.production,l->start)<0 || tempo_tag_cmp(e.production,l->grant.allowed)>0 ||
            (l->reported && tempo_tag_cmp(e.production,l->result.reached)>0)) {
            tempo_wire_effects_free(batch);
            return fail(l,TEMPO_ERR_PARTICIPANT,"output batch production violates grant/reached boundary");
        }
        if (!has_effect || tempo_tag_cmp(e.production,latest)>0) latest=e.production;
        has_effect=true;
    }
    tempo_wire_effects_free(batch);
    if (!r && (rc=retain(l,frame,&r))<0) return rc;
    rc=tempo_wire_unpack_effects(r->frame,maximum,out); if (rc<0) return fail(l,rc,"cannot index retained output batch");
    l->latest_production=latest; l->has_effect=has_effect;
    if (m->sequence>l->latest_effect_sequence) l->latest_effect_sequence=m->sequence;
    return TEMPO_OK;
}
int tempo_request_ledger_registered(tempo_request_ledger_t *l,uint64_t sequence)
{
    if (!l || !sequence) return TEMPO_ERR_INVALID_ARG;
    if (l->failure) return l->failure;
    if (sequence<=l->retired) return TEMPO_COORD_DUPLICATE;
    receipt *r=find(l,sequence);
    if (!r || (tempo_wire_message(r->frame)->type!=TEMPO_WIRE_EVENT && tempo_wire_message(r->frame)->type!=TEMPO_WIRE_OUTPUT_BATCH)) return fail(l,TEMPO_ERR_STATE,"effect was not prepared before registration");
    if (r->registered) return TEMPO_COORD_DUPLICATE;
    return registered(l,r);
}
int tempo_request_ledger_reached(tempo_request_ledger_t *l,const tempo_wire_frame_t *frame)
{
    receipt *r; int rc=inspect(l,frame,TEMPO_WIRE_REACHED,&r); if (rc!=TEMPO_OK) return rc;
    const tempo_wire_message_t *m=tempo_wire_message(frame); tempo_step_result_t result;
    rc=tempo_wire_unpack_reached(frame,&result); if (rc<0) return fail(l,rc,"malformed reached result");
    if (result.request_id<l->request.request_id) {
        if (!r && (rc=retain(l,frame,&r))<0) return rc;
        rc=registered(l,r); return rc<0?rc:TEMPO_COORD_STALE;
    }
    if (!l->authorized || result.request_id!=l->request.request_id || m->covered_sequence!=m->sequence-1 || m->sequence<=l->request_sequence ||
        l->latest_effect_sequence>m->covered_sequence ||
        tempo_tag_cmp(result.reached,l->start)<0 || tempo_tag_cmp(result.reached,l->grant.allowed)>0 ||
        (!tempo_tag_cmp(result.reached,l->grant.allowed) && result.phase>l->grant.phase) ||
        (result.reason==TEMPO_TARGET_REACHED && tempo_tag_cmp(result.reached,l->grant.allowed)) ||
        (l->has_effect && tempo_tag_cmp(l->latest_production,result.reached)>0))
        return fail(l,TEMPO_ERR_PARTICIPANT,"reached result violates grant or effect coverage");
    if (l->reported) {
        if (tempo_tag_cmp(result.reached,l->result.reached) || result.phase!=l->result.phase || result.reason!=l->result.reason)
            return fail(l,TEMPO_ERR_STATE,"conflicting repeated completion");
        /* A new transport sequence may carry the same idempotent report. */
    }
    if (!r && (rc=retain(l,frame,&r))<0) return rc;
    if ((rc=registered(l,r))<0) return rc;
    if (l->reported) return TEMPO_COORD_DUPLICATE;
    l->result=result; l->report_coverage=m->covered_sequence; l->report_sequence=m->sequence; l->reported=true; return TEMPO_OK;
}
int tempo_request_ledger_ready(const tempo_request_ledger_t *l,tempo_step_result_t *out)
{
    if (!l || !out) return TEMPO_ERR_INVALID_ARG;
    memset(out,0,sizeof(*out)); if (l->failure) return l->failure;
    if (!l->reported || l->accepted || tempo_stream_prefix(l->stream)<l->report_coverage) return TEMPO_WAITING;
    *out=l->result; return TEMPO_OK;
}
int tempo_request_ledger_accept(tempo_request_ledger_t *l,uint64_t id)
{
    if (!l || !id) return TEMPO_ERR_INVALID_ARG;
    if (l->failure) return l->failure;
    if (id<l->request.request_id) return TEMPO_COORD_STALE;
    if (id!=l->request.request_id) return fail(l,TEMPO_ERR_STATE,"accept mismatched request");
    if (l->accepted) return TEMPO_COORD_DUPLICATE;
    tempo_step_result_t ignored; int rc=tempo_request_ledger_ready(l,&ignored); if (rc!=TEMPO_OK) return rc;
    l->accepted=true; return TEMPO_OK;
}
uint64_t tempo_request_ledger_prefix(const tempo_request_ledger_t *l) { return l?tempo_stream_prefix(l->stream):0; }
int tempo_request_ledger_retire(tempo_request_ledger_t *l,uint64_t prefix)
{
    if (!l) return TEMPO_ERR_INVALID_ARG;
    if (l->failure) return l->failure;
    if (prefix>tempo_stream_prefix(l->stream) || prefix<l->retired) return TEMPO_ERR_INVALID_ARG;
    uint32_t n=0;
    while (n<l->count && tempo_wire_message(l->records[n].frame)->sequence<=prefix) {
        size_t size; tempo_wire_bytes(l->records[n].frame,&size); l->bytes-=size; tempo_wire_frame_free(l->records[n++].frame);
    }
    memmove(l->records,l->records+n,(l->count-n)*sizeof(*l->records)); l->count-=n; l->retired=prefix; return TEMPO_OK;
}
int tempo_request_ledger_reset(tempo_request_ledger_t *l,uint64_t epoch)
{
    if (!l || epoch<=l->cfg.epoch) return TEMPO_ERR_INVALID_ARG;
    tempo_stream_t *stream=tempo_stream_new(epoch,l->cfg.worker,l->cfg.receive_window); if (!stream) return TEMPO_ERR_NO_MEMORY;
    for (uint32_t i=0;i<l->count;i++) tempo_wire_frame_free(l->records[i].frame);
    tempo_stream_free(l->stream); l->stream=stream; l->cfg.epoch=epoch; l->count=0; l->bytes=l->retired=l->report_coverage=l->report_sequence=l->request_sequence=l->latest_effect_sequence=0;
    memset(&l->request,0,sizeof(l->request)); memset(&l->grant,0,sizeof(l->grant)); memset(&l->result,0,sizeof(l->result));
    l->authorized=l->reported=l->accepted=l->has_effect=false; l->failure=0; l->error[0]=0; return TEMPO_OK;
}
const char *tempo_request_ledger_error(const tempo_request_ledger_t *l) { return l?l->error:"invalid request ledger"; }
