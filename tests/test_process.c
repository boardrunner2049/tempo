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
#include "timing_fixture.h"
static int sockets[5][2]; static unsigned edges;
static uint64_t run_epoch=17;
static bool event_mode,event_director;
static uint64_t millis(void) { struct timespec t; clock_gettime(CLOCK_MONOTONIC,&t); return (uint64_t)t.tv_sec*1000+(uint64_t)t.tv_nsec/1000000; }
static void pause_io(void) { struct timespec p={.tv_nsec=100000}; nanosleep(&p,NULL); }
static void tcp_pair(int fds[2])
{
    int listener=socket(AF_INET,SOCK_STREAM,0); CHECK(listener>=0);
    struct sockaddr_in a={.sin_family=AF_INET,.sin_addr.s_addr=htonl(INADDR_LOOPBACK)}; socklen_t size=sizeof(a);
    OK(bind(listener,(struct sockaddr *)&a,size)); OK(listen(listener,1)); OK(getsockname(listener,(struct sockaddr *)&a,&size));
    fds[0]=socket(AF_INET,SOCK_STREAM,0); CHECK(fds[0]>=0); OK(connect(fds[0],(struct sockaddr *)&a,size));
    fds[1]=accept(listener,NULL,NULL); CHECK(fds[1]>=0); close(listener);
    int one=1; for(unsigned i=0;i<2;i++) OK(setsockopt(fds[i],IPPROTO_TCP,TCP_NODELAY,&one,sizeof(one)));
}
static void retain(const int *fds,unsigned count)
{
    for(unsigned i=0;i<edges;i++) for(unsigned j=0;j<2;j++) {
        bool keep=false; for(unsigned k=0;k<count;k++) keep|=sockets[i][j]==fds[k];
        if(!keep) close(sockets[i][j]);
    }
}
static tempo_wire_peer_config_t peer_config(int fd,const char *name)
{ return (tempo_wire_peer_config_t){TEMPO_V2_INIT(tempo_wire_peer_config_t),.fd=fd,.name=name,.max_payload=4096,.max_queued_bytes=8192}; }
static void add(tempo_broker_t *b,int fd,uint32_t endpoint,tempo_broker_peer_role_t role)
{
    tempo_wire_peer_config_t c=peer_config(fd,"native run endpoint"); uint32_t index;
    OK(tempo_broker_add_peer(b,endpoint,role,&c,&index)); OK(tempo_broker_add_route(b,endpoint,index));
}
static void broker_child(bool nested,unsigned which,bool death)
{
    tempo_broker_config_t c={TEMPO_V2_INIT(tempo_broker_config_t),.id=10+which,.authority=0,.epoch=run_epoch,.max_peers=3,.max_routes=8};
    tempo_broker_t *b=tempo_broker_new(&c); CHECK(b); int own[3];
    if(!which) {
        own[0]=sockets[0][1]; own[1]=sockets[1][0]; own[2]=sockets[2][0]; retain(own,3);
        add(b,own[0],0,TEMPO_BROKER_COORDINATOR);
        add(b,own[1],nested?11:1,nested?TEMPO_BROKER_CHILD:TEMPO_BROKER_WORKER);
        add(b,own[2],nested?12:2,nested?TEMPO_BROKER_CHILD:TEMPO_BROKER_WORKER);
        if(nested) { OK(tempo_broker_add_route(b,1,1)); OK(tempo_broker_add_route(b,2,2)); }
    } else {
        own[0]=sockets[which][1]; own[1]=sockets[which+2][0]; retain(own,2);
        add(b,own[0],10,TEMPO_BROKER_PARENT); add(b,own[1],which,TEMPO_BROKER_WORKER);
    }
    OK(tempo_broker_start(b)); int rc=TEMPO_WAITING; uint64_t until=millis()+15000;
    while(millis()<until) { rc=tempo_broker_progress(b,1,5+which); if(rc<0 || rc==TEMPO_COMPLETE) break; pause_io(); }
    if(death) CHECK(rc<0); else { if(rc!=TEMPO_COMPLETE) fprintf(stderr,"broker %u: %s\n",which,tempo_broker_error(b)); CHECK_I(rc,TEMPO_COMPLETE); }
    tempo_broker_free(b); _exit(TEST_RESULT());
}
static tempo_plan_t *make_plan(tempo_time_t delay,bool reverse,uint32_t *src,uint32_t *dst)
{
    if(!event_mode) return plan(delay,reverse,src,dst);
    tempo_federation_spec_t *s=tempo_spec_new(); OK(tempo_spec_set_end_time(s,2000000));
    OK(tempo_spec_set_policy(s,event_director?"event":"conservative"));
    OK(tempo_spec_add_participant(s,"source","fixture",src)); OK(tempo_spec_add_participant(s,"destination","fixture",dst));
    OK(tempo_spec_add_port(s,*src,"tick",TEMPO_PORT_INPUT,TEMPO_TYPE_FLOAT64,0,NULL));
    OK(tempo_spec_add_port(s,*src,"out",TEMPO_PORT_OUTPUT,TEMPO_TYPE_FLOAT64,0,NULL));
    OK(tempo_spec_add_port(s,*dst,"in",TEMPO_PORT_INPUT,TEMPO_TYPE_FLOAT64,0,NULL));
    OK(tempo_spec_add_port(s,*dst,"state",TEMPO_PORT_OUTPUT,TEMPO_TYPE_FLOAT64,0,NULL));
    tempo_connection_config_t link={TEMPO_V2_INIT(tempo_connection_config_t),.kind=TEMPO_COMM_EVENT};
    OK(tempo_spec_connect(s,"source.out","destination.in",&link,NULL));
    tempo_plan_t *p=tempo_compile(s,NULL); CHECK(p); tempo_spec_free(s); return p;
}
static int registered_init(void *self,const tempo_adapter_context_t *ctx,tempo_capabilities_v2_t *actual)
{
    int rc=initialize(self,ctx,actual); model *m=self;
    if(rc!=TEMPO_OK || !m->source) return rc;
    tempo_payload_t one={.type=TEMPO_TYPE_FLOAT64,.scalar.f64=1};
    return tempo_schedule(ctx,0,tempo_tag(300000,0),&one);
}
static int registered_event(void *self,const tempo_message_t *e)
{
    model *m=self; m->time=e->receive.time; m->reactions++; m->delivered=e->receive.time;
    if(m->source) {
        tempo_payload_t one={.type=TEMPO_TYPE_FLOAT64,.scalar.f64=1};
        for(unsigned i=0;i<2;i++) { int rc=tempo_emit(m->ctx,0,e->receive,&one); if(rc<0) return rc; m->emitted++; }
    } else { m->integral+=e->value.scalar.f64; m->ctx->outputs[0].scalar.f64=m->integral; }
    return TEMPO_OK;
}
static tempo_adapter_t selected_adapter(void)
{
    tempo_adapter_t a=adapter;
    if(event_mode) {
        a.capabilities.features=TEMPO_FEATURE_EVENT|TEMPO_FEATURE_REGISTERED_WORK;
        a.initialize=registered_init; a.event=registered_event; a.advance=NULL; a.output_bound=NULL;
    }
    return a;
}
static int die_advance(void *self,const tempo_time_grant_t *g,tempo_step_result_t *r) { _exit(7); }
static void worker_child(bool nested,unsigned endpoint,tempo_time_t delay,bool reverse,bool death)
{
    int fd=sockets[nested?endpoint+2:endpoint][1]; retain(&fd,1);
    uint32_t src,dst; tempo_plan_t *p=make_plan(delay,reverse,&src,&dst);
    model m={.source=endpoint==1}; tempo_adapter_t a=selected_adapter(); if(death && endpoint==1) a.advance=die_advance;
    tempo_worker_config_t cfg={TEMPO_V2_INIT(tempo_worker_config_t),.participant=endpoint==1?src:dst,.max_effects=16,.max_payload=4096,.max_effect_bytes=4096};
    tempo_worker_t *w=tempo_worker_new(p,&cfg,&a,&m); CHECK(w);
    tempo_wire_peer_config_t pc=peer_config(fd,"root authority"); tempo_wire_peer_t *peer=NULL; OK(tempo_wire_peer_new(&pc,&peer));
    tempo_worker_session_config_t sc={TEMPO_V2_INIT(tempo_worker_session_config_t),.worker=endpoint,.authority=0,.epoch=run_epoch,
        .max_payload=4096,.max_receipts=512,.max_receipt_bytes=131072};
    tempo_wire_message_t old={TEMPO_V2_INIT(tempo_wire_message_t),.type=TEMPO_WIRE_REGISTER,.source=endpoint,.origin=endpoint,.destination=0,.epoch=run_epoch-1,.sequence=1};
    tempo_wire_frame_t *stale=NULL; OK(tempo_wire_encode(&old,4096,&stale)); OK(tempo_wire_send(peer,stale));
    tempo_worker_session_t *s=tempo_worker_session_new(w,peer,&sc); CHECK(s);
    int rc=TEMPO_WAITING; uint64_t until=millis()+15000;
    while(millis()<until) { rc=tempo_worker_session_progress(s,1,3+endpoint); if(rc<0 || rc==TEMPO_COMPLETE) break; if(rc==TEMPO_WAITING) pause_io(); }
    if(death) CHECK(rc<0); else {
        if(rc!=TEMPO_COMPLETE) fprintf(stderr,"worker %u: %s\n",endpoint,tempo_worker_session_error(s));
        CHECK_I(rc,TEMPO_COMPLETE);
        if(event_mode) { CHECK_U64(m.time,300000); CHECK_U64(m.reactions,endpoint==1?1:2); if(endpoint==2) CHECK_F(m.integral,2,0); }
        else { CHECK_U64(m.time,2000000);
        if(endpoint==2) { CHECK_U64(m.delivered,300000+delay); CHECK_U64(m.reactions,1); CHECK_F(m.integral,1700000-delay,0.1); }
        else CHECK_U64(m.emitted,1);
        }
    }
    tempo_worker_session_free(s); CHECK_U64(m.destroyed,1); tempo_plan_free(p); _exit(TEST_RESULT());
}
static tempo_runtime_config_t runtime_config(void)
{ return (tempo_runtime_config_t){TEMPO_V2_INIT(tempo_runtime_config_t),.end=2000000,.work_budget=2,.max_microsteps=32,.max_payload=4096,.max_pending=128}; }
static tempo_conservative_config_t policy_config(void)
{ return (tempo_conservative_config_t){TEMPO_V2_INIT(tempo_conservative_config_t),.window=1000000,.stall_limit=8}; }
static tempo_message_t local(tempo_time_t delay,bool reverse)
{
    uint32_t src,dst; tempo_plan_t *p=make_plan(delay,reverse,&src,&dst); tempo_runtime_config_t cfg=runtime_config();
    tempo_runtime_t *r=tempo_runtime_new(p,&cfg); CHECK(r); OK(tempo_runtime_set_epoch(r,run_epoch));
    tempo_adapter_t a=selected_adapter();
    model source={.source=1},destination={0}; OK(tempo_runtime_bind(r,src,&a,&source)); OK(tempo_runtime_bind(r,dst,&a,&destination));
    tempo_conservative_config_t pc=policy_config(); OK(tempo_runtime_start(r,event_director?tempo_event_policy():tempo_conservative_policy(),event_director?NULL:&pc)); CHECK_I(tempo_runtime_run(r),TEMPO_COMPLETE);
    CHECK_F(destination.integral,event_mode?2:1700000-delay,0.1); CHECK_U64(tempo_runtime_committed_count(r),event_mode?3:1);
    tempo_message_t record={0}; const tempo_message_t *e=tempo_runtime_committed_event(r,0); CHECK(e); if(e) record=*e;
    tempo_runtime_free(r); tempo_plan_free(p); return record;
}
static void distributed(bool nested,tempo_time_t delay,bool reverse,bool death,const tempo_message_t *reference)
{
    edges=nested?5:3; for(unsigned i=0;i<edges;i++) tcp_pair(sockets[i]); pid_t children[5]; unsigned count=0;
    for(unsigned i=0;i<(nested?3u:1u);i++) { pid_t pid=fork(); CHECK(pid>=0); if(!pid) broker_child(nested,i,death); children[count++]=pid; }
    for(unsigned i=1;i<=2;i++) { pid_t pid=fork(); CHECK(pid>=0); if(!pid) worker_child(nested,i,delay,reverse,death); children[count++]=pid; }
    int fd=sockets[0][0]; retain(&fd,1); tempo_wire_peer_config_t wire=peer_config(fd,"root broker"); tempo_wire_peer_t *peer=NULL; OK(tempo_wire_peer_new(&wire,&peer));
    uint32_t src,dst; tempo_plan_t *p=make_plan(delay,reverse,&src,&dst); tempo_runtime_config_t cfg=runtime_config(); tempo_runtime_t *r=tempo_runtime_new(p,&cfg); CHECK(r);
    tempo_process_config_t c={TEMPO_V2_INIT(tempo_process_config_t),.authority=0,.epoch=run_epoch,.max_workers=2,.max_payload=4096,.max_effects=16,
        .receive_window=1024,.max_receipts=1024,.io_budget=11,.timeout_ms=5000,.max_receipt_bytes=262144};
    tempo_process_t *process=tempo_process_new(r,peer,&c); CHECK(process);
    OK(tempo_process_add_worker(process,src,1)); OK(tempo_process_add_worker(process,dst,2)); OK(tempo_process_bind(process));
    tempo_conservative_config_t policy=policy_config(); int rc=tempo_runtime_start(r,event_director?tempo_event_policy():tempo_conservative_policy(),event_director?NULL:&policy);
    if(rc==TEMPO_OK) rc=tempo_runtime_run(r);
    if(death) { CHECK(rc<0); CHECK(strstr(tempo_runtime_error(r),"worker 1 participant 'source'")); }
    else {
        if(rc!=TEMPO_COMPLETE) fprintf(stderr,"authority: %s / %s\n",tempo_runtime_error(r),tempo_process_error(process));
        CHECK_I(rc,TEMPO_COMPLETE); CHECK_U64(tempo_runtime_committed_count(r),event_mode?3:1);
        tempo_payload_t value; OK(tempo_runtime_value(r,dst,TEMPO_PORT_OUTPUT,0,&value)); CHECK_F(value.scalar.f64,event_mode?2:1700000-delay,0.1);
        const tempo_message_t *e=tempo_runtime_committed_event(r,0); CHECK(e);
        if(e && reference) {
            CHECK_I(tempo_semantic_key_compare(&e->order,&reference->order),0); CHECK_I(tempo_tag_cmp(e->production,reference->production),0);
            CHECK_U64(e->receive.time,300000+delay); CHECK_U64(e->receive.microstep,event_mode?0:(delay?0:1)); CHECK_F(e->value.scalar.f64,1,0); CHECK_U64(e->epoch,run_epoch);
        }
        if(event_mode) {
            const tempo_message_t *a=tempo_runtime_committed_event(r,1),*b=tempo_runtime_committed_event(r,2);
            CHECK(a && b); if(a && b) {
                CHECK(a->instance!=b->instance); CHECK_U64(a->receive.time,300000); CHECK_U64(b->receive.time,300000);
                CHECK_U64(a->receive.microstep,1); CHECK_U64(b->receive.microstep,1); CHECK(a->order.emission<b->order.emission);
            }
        }
        uint32_t brokers[]={11,12,10}; if(rc==TEMPO_COMPLETE) OK(tempo_process_close(process,nested?brokers:brokers+2,nested?3:1));
    }
    tempo_runtime_free(r); tempo_process_free(process); tempo_plan_free(p);
    for(unsigned i=0;i<count;i++) {
        int status=0; pid_t done=0; uint64_t until=millis()+6000;
        while(millis()<until && !(done=waitpid(children[i],&status,WNOHANG))) pause_io();
        if(!done) { kill(children[i],SIGKILL); waitpid(children[i],&status,0); CHECK(false); }
        CHECK(WIFEXITED(status)); if(WIFEXITED(status)) CHECK_I(WEXITSTATUS(status),death && i==count-2?7:0);
    }
}
static void equivalence(void)
{
    tempo_time_t delays[]={0,200000,1000000};
    for(unsigned reverse=0;reverse<2;reverse++) for(unsigned d=0;d<3;d++) {
        tempo_message_t reference=local(delays[d],reverse);
        distributed(false,delays[d],reverse,false,&reference); distributed(true,delays[d],reverse,false,&reference);
    }
}
static void worker_death(void) { distributed(true,200000,false,true,NULL); }
static void epoch_setup(void)
{
    uint32_t src,dst; tempo_plan_t *p=plan(0,false,&src,&dst); tempo_runtime_config_t cfg=runtime_config();
    tempo_runtime_t *r=tempo_runtime_new(p,&cfg); CHECK(r); CHECK_U64(tempo_runtime_epoch(r),1);
    OK(tempo_runtime_set_epoch(r,17)); tempo_payload_t value={.type=TEMPO_TYPE_FLOAT64,.scalar.f64=1};
    OK(tempo_runtime_inject(r,dst,0,tempo_tag(100,0),&value));
    CHECK_I(tempo_runtime_set_epoch(r,18),TEMPO_ERR_STATE); CHECK_U64(tempo_runtime_epoch(r),17);
    OK(tempo_runtime_set_epoch(r,17)); tempo_runtime_free(r); tempo_plan_free(p);
}
static void registered_policies(void)
{
    event_mode=true;
    for(unsigned policy=0;policy<2;policy++) {
        event_director=policy==0; run_epoch++;
        tempo_message_t reference=local(0,false);
        distributed(false,0,false,false,&reference); distributed(true,0,false,false,&reference);
    }
    event_mode=event_director=false;
}
static void fresh_run_epochs(void)
{
    for(unsigned i=0;i<2;i++) {
        run_epoch++; tempo_message_t reference=local(200000,false);
        distributed(true,200000,false,false,&reference);
    }
}
int main(void) { RUN(epoch_setup); RUN(equivalence); RUN(registered_policies); RUN(fresh_run_epochs); RUN(worker_death); return TEST_RESULT(); }
