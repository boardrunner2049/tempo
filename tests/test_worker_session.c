#define _POSIX_C_SOURCE 200809L
#include "tempo/tempo.h"
#include "tempo_test.h"
#include <netinet/in.h>
#include <netinet/tcp.h>
#include <signal.h>
#include <sys/socket.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>
#define OK(x) CHECK_I((x),TEMPO_OK)
static uint64_t millis(void) { struct timespec t; clock_gettime(CLOCK_MONOTONIC,&t); return (uint64_t)t.tv_sec*1000+(uint64_t)t.tv_nsec/1000000; }
static void pause_io(void) { struct timespec t={.tv_nsec=100000}; nanosleep(&t,NULL); }
static void put64(uint8_t *p,uint64_t v) { for(unsigned i=0;i<8;i++) p[i]=(uint8_t)(v>>(56-8*i)); }
static uint32_t get32(const uint8_t *p) { return (uint32_t)p[0]<<24|(uint32_t)p[1]<<16|(uint32_t)p[2]<<8|p[3]; }
static void tcp_pair(int fds[2])
{
    int listener=socket(AF_INET,SOCK_STREAM,0); CHECK(listener>=0);
    struct sockaddr_in a={.sin_family=AF_INET,.sin_addr.s_addr=htonl(INADDR_LOOPBACK)}; socklen_t size=sizeof(a);
    OK(bind(listener,(struct sockaddr *)&a,size)); OK(listen(listener,1)); OK(getsockname(listener,(struct sockaddr *)&a,&size));
    fds[0]=socket(AF_INET,SOCK_STREAM,0); CHECK(fds[0]>=0); OK(connect(fds[0],(struct sockaddr *)&a,size));
    fds[1]=accept(listener,NULL,NULL); CHECK(fds[1]>=0); close(listener);
    int one=1; for(unsigned i=0;i<2;i++) OK(setsockopt(fds[i],IPPROTO_TCP,TCP_NODELAY,&one,sizeof(one)));
}
static tempo_wire_peer_t *peer(int fd,const char *name)
{
    tempo_wire_peer_config_t c={TEMPO_V2_INIT(tempo_wire_peer_config_t),.fd=fd,.name=name,.max_payload=4096,.max_queued_bytes=8192};
    tempo_wire_peer_t *p=NULL; OK(tempo_wire_peer_new(&c,&p)); return p;
}
typedef struct model { const tempo_adapter_context_t *ctx; int64_t state; unsigned events,advances,destroyed; bool fired,die; } model;
static int initialize(void *self,const tempo_adapter_context_t *ctx,tempo_capabilities_v2_t *actual)
{
    model *m=self; m->ctx=ctx;
    tempo_payload_t v={.type=TEMPO_TYPE_INT64,.scalar.i64=10}; return tempo_schedule(ctx,0,ctx->start,&v);
}
static int event(void *self,const tempo_message_t *e)
{
    model *m=self; m->events++; m->state+=e->value.scalar.i64; m->ctx->outputs[0].scalar.i64=m->state;
    tempo_payload_t v={.type=TEMPO_TYPE_INT64,.scalar.i64=m->state}; return tempo_emit(m->ctx,0,e->receive,&v);
}
static int advance(void *self,const tempo_time_grant_t *g,tempo_step_result_t *r)
{
    model *m=self; if (m->die) _exit(7); m->advances++;
    *r=(tempo_step_result_t){.request_id=g->request_id,.reached=g->allowed,.phase=g->phase,.reason=TEMPO_FINISHED};
    if (!m->fired && g->allowed.time>=7300000) {
        m->fired=true; m->state++; m->ctx->outputs[0].scalar.i64=m->state; r->reached=tempo_tag(7300000,0); r->phase=TEMPO_CLOSED_BOUNDARY; r->reason=TEMPO_EVENT;
        tempo_payload_t v={.type=TEMPO_TYPE_INT64,.scalar.i64=m->state}; return tempo_emit(m->ctx,0,r->reached,&v);
    }
    return TEMPO_OK;
}
static int bound(void *self,tempo_bound_t *b)
{
    model *m=self; *b=(tempo_bound_t){.known=1,.tag={m->fired?TEMPO_TIME_NEVER:7300000,0},.phase=TEMPO_PRE_EVENT}; return TEMPO_OK;
}
static void destroy(void *self) { ((model *)self)->destroyed++; }
static const tempo_adapter_t adapter={TEMPO_V2_INIT(tempo_adapter_t),.name="native-session-fixture",
    .capabilities={TEMPO_V2_INIT(tempo_capabilities_v2_t),.resolution=1,
        .features=TEMPO_FEATURE_EVENT|TEMPO_FEATURE_VARIABLE_STEP|TEMPO_FEATURE_PRE_EVENT|TEMPO_FEATURE_EARLY_RETURN|TEMPO_FEATURE_OUTPUT_BOUND},
    .initialize=initialize,.event=event,.advance=advance,.output_bound=bound,.destroy=destroy};
static tempo_plan_t *plan(void)
{
    tempo_federation_spec_t *s=tempo_spec_new(); uint32_t id; OK(tempo_spec_set_end_time(s,10000000));
    OK(tempo_spec_add_participant(s,"native","fixture",&id));
    OK(tempo_spec_add_port(s,id,"in",TEMPO_PORT_INPUT,TEMPO_TYPE_INT64,0,NULL));
    OK(tempo_spec_add_port(s,id,"out",TEMPO_PORT_OUTPUT,TEMPO_TYPE_INT64,0,NULL));
    tempo_plan_t *p=tempo_compile(s,NULL); CHECK(p); tempo_spec_free(s); return p;
}
enum scenario { NORMAL,CONFLICT,STALE_GRANT,RESOURCE,DEATH };
static void child(int fd,enum scenario scenario)
{
    tempo_plan_t *p=plan(); model m={.die=scenario==DEATH};
    tempo_worker_config_t wc={TEMPO_V2_INIT(tempo_worker_config_t),.participant=0,.max_effects=16,.max_payload=4096,.max_effect_bytes=4096};
    tempo_worker_t *w=tempo_worker_new(p,&wc,&adapter,&m); CHECK(w);
    tempo_worker_session_config_t cfg={TEMPO_V2_INIT(tempo_worker_session_config_t),.worker=1,.authority=0,.epoch=17,
        .max_payload=4096,.max_receipts=scenario==RESOURCE?1:16,.max_receipt_bytes=65536};
    tempo_worker_session_t *s=tempo_worker_session_new(w,peer(fd,"authority"),&cfg); CHECK(s);
    int rc=TEMPO_WAITING; uint64_t deadline=millis()+10000;
    while (millis()<deadline) { rc=tempo_worker_session_progress(s,1,3); if (rc<0 || rc==TEMPO_COMPLETE) break; if (rc==TEMPO_WAITING) pause_io(); }
    if (scenario==NORMAL) { CHECK_I(rc,TEMPO_COMPLETE); CHECK_U64(m.events,1); CHECK_U64(m.advances,2); CHECK_I(m.state,11); }
    else { CHECK(rc<0); CHECK_U64(m.events,0); CHECK_U64(m.advances,0); CHECK(strstr(tempo_worker_session_error(s),"worker endpoint 1 operation")); }
    tempo_worker_session_free(s); CHECK_U64(m.destroyed,1); tempo_plan_free(p); _exit(TEST_RESULT());
}
static tempo_wire_message_t envelope(tempo_wire_type_t type,uint64_t sequence,uint64_t request)
{ return (tempo_wire_message_t){TEMPO_V2_INIT(tempo_wire_message_t),.type=type,.source=0,.origin=0,.destination=1,.epoch=17,.sequence=sequence,.request_id=request}; }
static void send_raw(tempo_wire_peer_t *p,tempo_wire_message_t m,const uint8_t *bytes,uint32_t size)
{
    m.payload=bytes; m.payload_size=size; tempo_wire_frame_t *f=NULL; OK(tempo_wire_encode(&m,4096,&f)); OK(tempo_wire_send(p,f));
}
static tempo_wire_frame_t *read_frame(tempo_wire_peer_t *p,uint64_t *sequence,bool eof_ok)
{
    uint64_t deadline=millis()+5000; tempo_wire_frame_t *f=NULL;
    while(millis()<deadline) {
        int rc=tempo_wire_flush(p,5); if(rc<0) { CHECK(eof_ok); if(eof_ok) CHECK(strstr(tempo_wire_peer_error(p),"native worker")); return NULL; }
        rc=tempo_wire_receive(p,5,&f);
        if (rc==TEMPO_PROGRESSED) { const tempo_wire_message_t *m=tempo_wire_message(f); CHECK_U64(m->sequence,++*sequence); CHECK_U64(m->epoch,17); CHECK_U64(m->origin,1); CHECK_U64(m->destination,0); return f; }
        if (rc==TEMPO_COMPLETE) { CHECK(eof_ok); return NULL; }
        if (rc<0) { CHECK(eof_ok); if(eof_ok) CHECK(strstr(tempo_wire_peer_error(p),"native worker")); return NULL; } pause_io();
    }
    CHECK(false); return NULL;
}
static bool expect(tempo_wire_peer_t *p,uint64_t *sequence,tempo_wire_type_t type,uint64_t id,int64_t value)
{
    tempo_wire_frame_t *f=read_frame(p,sequence,false); if(!f) return false;
    const tempo_wire_message_t *m=tempo_wire_message(f); CHECK_I(m->type,type); CHECK_U64(m->request_id,id);
    CHECK_U64(m->covered_sequence,m->sequence-1);
    if (type==TEMPO_WIRE_REGISTER) { CHECK_U64(m->payload_size,8); if(m->payload_size==8) { CHECK_U64(get32(m->payload),0); CHECK_U64(get32(m->payload+4),2); } }
    if (type==TEMPO_WIRE_CAPABILITIES) { tempo_capabilities_v2_t c; OK(tempo_wire_unpack_capabilities(f,&c)); CHECK(c.features&TEMPO_FEATURE_EVENT); }
    if (type==TEMPO_WIRE_OUTPUT_BATCH) {
        tempo_wire_effects_t *b=NULL; OK(tempo_wire_unpack_effects(f,16,&b)); CHECK_U64(tempo_wire_effects_count(b),value<0?1:2);
        if (value>=0) { tempo_worker_effect_t e; OK(tempo_wire_effect_at(b,0,&e)); CHECK_I(e.value.scalar.i64,value); if(value==11) CHECK_U64(e.production.time,7300000); }
        tempo_worker_effect_t snapshot; OK(tempo_wire_effect_at(b,value<0?0:1,&snapshot));
        CHECK_I(snapshot.kind,TEMPO_WORKER_VALUE); CHECK_I(snapshot.value.scalar.i64,id==91?0:(value<0?11:value));
        CHECK_U64(snapshot.production.time,id==91||value==10?0:(value<0?10000000:7300000));
        tempo_wire_effects_free(b);
    }
    if (type==TEMPO_WIRE_BOUND_UPDATE) { tempo_bound_t b; OK(tempo_wire_unpack_bound(f,&b)); CHECK_U64(b.tag.time,(uint64_t)value); }
    if (type==TEMPO_WIRE_TIME_REQUEST) { tempo_time_request_t r; OK(tempo_wire_unpack_request(f,&r)); CHECK_U64(r.desired.time,10000000); }
    if (type==TEMPO_WIRE_REACHED) { tempo_step_result_t r; OK(tempo_wire_unpack_reached(f,&r)); CHECK_U64(r.reached.time,(uint64_t)value); CHECK_I(r.reason,value==7300000?TEMPO_EVENT:TEMPO_FINISHED); }
    if (type==TEMPO_WIRE_FAILURE) { CHECK(m->payload_size>=4); if(m->payload_size>=4) CHECK((int32_t)get32(m->payload)<0); }
    tempo_wire_frame_free(f); return true;
}
static void run(enum scenario scenario)
{
    int fds[2]; tcp_pair(fds); pid_t pid=fork(); CHECK(pid>=0);
    if(pid==0) { close(fds[0]); child(fds[1],scenario); }
    close(fds[1]); tempo_wire_peer_t *p=peer(fds[0],"native worker"); uint64_t seq=0; bool completed=false;
#define EXPECT(type,id,value) do { if(!expect(p,&seq,type,id,value)) goto cleanup; } while(0)
    EXPECT(TEMPO_WIRE_REGISTER,0,0); EXPECT(TEMPO_WIRE_CAPABILITIES,0,0);
    uint8_t init[16]={0}; put64(init+8,10000000);
    tempo_wire_message_t old=envelope(TEMPO_WIRE_INITIALIZE,99,91); old.epoch=16; send_raw(p,old,init,16);
    send_raw(p,envelope(TEMPO_WIRE_INITIALIZE,10,91),init,16);
    send_raw(p,envelope(TEMPO_WIRE_INITIALIZE,10,91),init,16); /* same command, once */
    EXPECT(TEMPO_WIRE_CAPABILITIES,91,0); EXPECT(TEMPO_WIRE_OUTPUT_BATCH,91,10);
    EXPECT(TEMPO_WIRE_BOUND_UPDATE,91,7300000); EXPECT(TEMPO_WIRE_READY,91,0); EXPECT(TEMPO_WIRE_TIME_REQUEST,1,0);
    if(scenario==CONFLICT) {
        init[15]++; send_raw(p,envelope(TEMPO_WIRE_INITIALIZE,10,91),init,16);
        EXPECT(TEMPO_WIRE_FAILURE,91,0); completed=true; goto cleanup;
    }
    tempo_wire_frame_t *f=NULL; tempo_wire_message_t m;
    if(scenario==STALE_GRANT || scenario==DEATH) {
        uint64_t id=scenario==STALE_GRANT?99:1; m=envelope(TEMPO_WIRE_TIME_GRANT,11,id);
        tempo_time_grant_t g={.request_id=id,.allowed={8000000,0},.phase=TEMPO_CLOSED_BOUNDARY};
        OK(tempo_wire_pack_grant(&m,&g,4096,&f)); OK(tempo_wire_send(p,f));
        if(scenario==STALE_GRANT) EXPECT(TEMPO_WIRE_FAILURE,99,0);
        else { f=read_frame(p,&seq,true); CHECK(!f); tempo_wire_frame_free(f); }
        completed=true; goto cleanup;
    }
    tempo_message_t e={.instance=100,.epoch=17,.origin_sequence=1,.source=0,.destination=0,.destination_port=0,
        .source_port=TEMPO_ID_ANY,.connection=TEMPO_ID_ANY,.flags=TEMPO_MESSAGE_TIMER,
        .value={.type=TEMPO_TYPE_INT64,.scalar.i64=10}};
    m=envelope(TEMPO_WIRE_EVENT,11,1);
    for(unsigned i=0;i<(scenario==RESOURCE?1u:2u);i++) { OK(tempo_wire_pack_event(&m,&e,4096,&f)); OK(tempo_wire_send(p,f)); }
    if(scenario==RESOURCE) { EXPECT(TEMPO_WIRE_FAILURE,1,0); completed=true; goto cleanup; }
    EXPECT(TEMPO_WIRE_OUTPUT_BATCH,1,10); EXPECT(TEMPO_WIRE_BOUND_UPDATE,1,7300000); EXPECT(TEMPO_WIRE_READY,1,0);
    tempo_time_grant_t g={.request_id=1,.allowed={8000000,0},.phase=TEMPO_CLOSED_BOUNDARY}; m=envelope(TEMPO_WIRE_TIME_GRANT,12,1);
    for(unsigned i=0;i<2;i++) { OK(tempo_wire_pack_grant(&m,&g,4096,&f)); OK(tempo_wire_send(p,f)); }
    EXPECT(TEMPO_WIRE_OUTPUT_BATCH,1,11); EXPECT(TEMPO_WIRE_BOUND_UPDATE,1,(int64_t)TEMPO_TIME_NEVER);
    EXPECT(TEMPO_WIRE_REACHED,1,7300000); EXPECT(TEMPO_WIRE_TIME_REQUEST,2,0);
    g.request_id=2; g.allowed=tempo_tag(10000000,0); g.phase=TEMPO_PRE_EVENT; m=envelope(TEMPO_WIRE_TIME_GRANT,13,2);
    OK(tempo_wire_pack_grant(&m,&g,4096,&f)); OK(tempo_wire_send(p,f));
    EXPECT(TEMPO_WIRE_OUTPUT_BATCH,2,-1); EXPECT(TEMPO_WIRE_REACHED,2,10000000); EXPECT(TEMPO_WIRE_FINISHED,2,0);
    send_raw(p,envelope(TEMPO_WIRE_SHUTDOWN,14,92),NULL,0); EXPECT(TEMPO_WIRE_SHUTDOWN,92,0); completed=true;
cleanup:
    tempo_wire_peer_free(p); if(!completed) kill(pid,SIGKILL);
    int status; CHECK_I(waitpid(pid,&status,0),pid); CHECK(WIFEXITED(status)); if(WIFEXITED(status)) CHECK_I(WEXITSTATUS(status),scenario==DEATH?7:0);
#undef EXPECT
}
static void native_session(void) { run(NORMAL); }
static void failures(void) { run(CONFLICT); run(STALE_GRANT); run(RESOURCE); run(DEATH); }
int main(void) { RUN(native_session); RUN(failures); return TEST_RESULT(); }
