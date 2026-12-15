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
#include "rollback_fixture.h"
static int sockets[5][2]; static unsigned edges;
static uint64_t run_epoch=17;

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
static void broker_child(void)
{
    int own[]={sockets[0][1],sockets[1][0],sockets[2][0],sockets[3][0]}; retain(own,4);
    tempo_broker_config_t c={TEMPO_V2_INIT(tempo_broker_config_t),.id=10,.authority=0,.epoch=run_epoch,.max_peers=4,.max_routes=8};
    tempo_broker_t *b=tempo_broker_new(&c); CHECK(b);
    for(unsigned i=0;i<4;i++) add(b,own[i],i,i?TEMPO_BROKER_WORKER:TEMPO_BROKER_COORDINATOR);
    OK(tempo_broker_start(b)); int rc=tempo_broker_run(b,1,7,15000);
    if(rc!=TEMPO_COMPLETE) fprintf(stderr,"broker: %s\n",tempo_broker_error(b));
    CHECK_I(rc,TEMPO_COMPLETE); tempo_broker_free(b); _exit(TEST_RESULT());
}
static int observed_event(void *self,const tempo_message_t *m)
{ int rc=event(self,m); model *p=self; p->ctx->outputs[0].scalar.i64=p->x; return rc; }
static void worker_child(unsigned endpoint)
{
    int fd=sockets[endpoint][1]; retain(&fd,1);
    tempo_plan_t *p=rollback_plan("time_warp"); model m={.kind=endpoint-1}; tempo_adapter_t a=adapter; a.event=observed_event;
    tempo_worker_config_t wc={TEMPO_V2_INIT(tempo_worker_config_t),.participant=endpoint-1,.max_effects=16,.max_payload=4096,.max_effect_bytes=4096};
    tempo_worker_t *w=tempo_worker_new(p,&wc,&a,&m); CHECK(w); OK(tempo_worker_enable_speculation(w,256,1048576));
    tempo_wire_peer_config_t pc=peer_config(fd,"authority"); tempo_wire_peer_t *peer=NULL; OK(tempo_wire_peer_new(&pc,&peer));
    tempo_worker_session_config_t sc={TEMPO_V2_INIT(tempo_worker_session_config_t),.worker=endpoint,.authority=0,.epoch=run_epoch,
        .max_payload=4096,.max_receipts=4096,.max_receipt_bytes=1048576};
    tempo_worker_session_t *s=tempo_worker_session_new(w,peer,&sc); CHECK(s);
    int rc=tempo_worker_session_run(s,1,5,15000);
    if(rc!=TEMPO_COMPLETE) fprintf(stderr,"worker %u: %s\n",endpoint,tempo_worker_session_error(s));
    CHECK_I(rc,TEMPO_COMPLETE); CHECK_I(m.x,endpoint==3?22:11);
    tempo_worker_session_free(s); CHECK_I(m.saved,m.released); CHECK(m.saved>0);
    tempo_plan_free(p); _exit(TEST_RESULT());
}
static void run_case(unsigned variant)
{
    edges=4; for(unsigned i=0;i<edges;i++) tcp_pair(sockets[i]); pid_t children[4];
    children[0]=fork(); CHECK(children[0]>=0); if(!children[0]) broker_child();
    for(unsigned i=1;i<4;i++) { children[i]=fork(); CHECK(children[i]>=0); if(!children[i]) worker_child(i); }
    int fd=sockets[0][0]; retain(&fd,1); tempo_wire_peer_config_t wc=peer_config(fd,"root broker");
    tempo_wire_peer_t *peer=NULL; OK(tempo_wire_peer_new(&wc,&peer));
    tempo_plan_t *p=rollback_plan("time_warp");
    tempo_runtime_config_t cfg={TEMPO_V2_INIT(tempo_runtime_config_t),.end=20,.work_budget=1,.max_microsteps=32,.max_payload=128,.max_pending=128,.diagnostic_capacity=4096};
    tempo_runtime_t *r=tempo_runtime_new(p,&cfg); CHECK(r);
    tempo_process_config_t pc={TEMPO_V2_INIT(tempo_process_config_t),.authority=0,.epoch=run_epoch,.max_workers=3,.max_payload=4096,.max_effects=16,
        .receive_window=4096,.max_receipts=4096,.io_budget=11,.timeout_ms=5000,.max_receipt_bytes=1048576};
    tempo_process_t *process=tempo_process_new(r,peer,&pc); CHECK(process); OK(tempo_process_enable_timewarp(process));
    for(unsigned i=0;i<3;i++) OK(tempo_process_add_worker(process,i,i+1));
    OK(tempo_process_bind(process));
    tempo_payload_t v={.type=TEMPO_TYPE_INT64,.scalar.i64=0}; OK(tempo_runtime_inject(r,0,0,tempo_tag(10,0),&v));
    v.scalar.i64=10; OK(tempo_runtime_inject(r,0,0,tempo_tag(5,0),&v));
    v.scalar.i64=99; OK(tempo_runtime_inject(r,0,0,tempo_tag(20,0),&v));
    if(variant==3) { v.scalar.i64=7; OK(tempo_runtime_inject(r,0,0,tempo_tag(2,0),&v)); }
    tempo_timewarp_stats_t stats={0}; uint32_t reverse[]={2,1,0};
    tempo_timewarp_delay_t delays[]={
        {.source=TEMPO_ID_ANY,.destination=0,.receive={5,0,0},.delay_turns=40},
        {.source=0,.destination=1,.receive={11,0,0},.delay_turns=100}};
    if(variant==2) delays[1]=(tempo_timewarp_delay_t){.source=TEMPO_ID_ANY,.destination=TEMPO_ID_ANY,.receive={TEMPO_TIME_NEVER,0,0},.negative=1,.delay_turns=80};
    tempo_timewarp_config_t c={TEMPO_V2_INIT(tempo_timewarp_config_t),.max_records=256,.max_frames=256,.max_bytes=1048576,
        .max_lead=20,.forward_batch=4,.statistics=&stats,.delays=delays,.delay_count=(variant==1||variant==2)?2:1,
        .duplicate_positive=2,.duplicate_negative=2};
    if(variant>=2) { c.order=reverse;c.order_count=3;c.reverse_delivery=1; }
    OK(tempo_runtime_start(r,tempo_timewarp_policy(),&c));
    int rc=TEMPO_PROGRESSED; bool provisional=false; unsigned sink=0; size_t consumed=0;
    for(unsigned turn=0;turn<1500 && rc==TEMPO_PROGRESSED;turn++) {
        rc=tempo_runtime_progress(r); tempo_payload_t values[3];
        for(unsigned i=0;i<3;i++) OK(tempo_runtime_value(r,i,TEMPO_PORT_OUTPUT,0,&values[i]));
        int early=variant==3?8:1;
        if(values[0].scalar.i64==early && values[1].scalar.i64==early && values[2].scalar.i64==2*early) {
            provisional=true; CHECK(tempo_tag_cmp(stats.gvt,tempo_tag(5,0))<=0);
            CHECK_U64(tempo_runtime_committed_count(r),variant==3?1:0);
            if(variant==3) CHECK(stats.retired>0);
        }
        while(consumed<tempo_runtime_committed_count(r)) {
            const tempo_message_t *m=tempo_runtime_committed_event(r,consumed++);
            if(m->destination==2) { sink++; CHECK_I(m->value.scalar.i64,22); }
        }
    }
    if(rc!=TEMPO_COMPLETE) fprintf(stderr,"variant %u: %s / %s\n",variant,tempo_runtime_error(r),tempo_process_error(process));
    CHECK_I(rc,TEMPO_COMPLETE); CHECK_U64(consumed,variant==3?5:4); CHECK_U64(sink,1);
    if(variant==1) CHECK(stats.anti_before_positive>0);
    else { CHECK(provisional); CHECK(tempo_runtime_statistics(r).rollbacks>=3); }
    CHECK(stats.duplicates>0); CHECK(stats.cancellations>0); CHECK(tempo_tag_cmp(stats.gvt,tempo_tag(20,0))>=0);
    for(unsigned i=0;i<3;i++) { tempo_payload_t value; OK(tempo_runtime_value(r,i,TEMPO_PORT_OUTPUT,0,&value)); CHECK_I(value.scalar.i64,i==2?22:11); }
    uint32_t broker=10; if(rc==TEMPO_COMPLETE) OK(tempo_process_close(process,&broker,1));
    tempo_runtime_free(r); tempo_process_free(process); tempo_plan_free(p);
    for(unsigned i=0;i<4;i++) {
        int status=0; pid_t done=0; uint64_t until=millis()+6000;
        while(millis()<until && !(done=waitpid(children[i],&status,WNOHANG))) pause_io();
        if(!done) { kill(children[i],SIGKILL); waitpid(children[i],&status,0); CHECK(false); }
        CHECK(WIFEXITED(status)); if(WIFEXITED(status)) CHECK_I(WEXITSTATUS(status),0);
    }
    run_epoch++;
}
static void cascade(void) { for(unsigned i=0;i<4;i++) run_case(i); }
static int huge_save(void *self,void **token,size_t *bytes)
{ int rc=save(self,token,bytes); *bytes=SIZE_MAX; return rc; }
static void worker_commit_contract(void)
{
    for(unsigned mode=0;mode<5;mode++) {
        tempo_plan_t *p=rollback_plan("time_warp"); model m={.kind=2};
        tempo_worker_config_t cfg={TEMPO_V2_INIT(tempo_worker_config_t),.participant=2,.max_effects=16,.max_payload=128,.max_effect_bytes=4096};
        tempo_adapter_t a=adapter; if(mode==4) a.save_state=huge_save;
        tempo_worker_t *w=tempo_worker_new(p,&cfg,&a,&m); CHECK(w);
        OK(tempo_worker_enable_speculation(w,2,mode==4?UINT64_MAX:mode==3?1:4096)); OK(tempo_worker_start(w)); OK(tempo_worker_acknowledge(w));
        uint64_t token=0,bytes=0;
        if(mode>=3) { CHECK_I(tempo_worker_save(w,&token,&bytes),TEMPO_ERR_OVERFLOW); CHECK_U64(token,0); }
        else {
            OK(tempo_worker_save(w,&token,&bytes)); CHECK(token && bytes);
            m.x=99; OK(tempo_worker_restore(w,token)); CHECK_I(m.x,0);
            OK(tempo_worker_commit(w,tempo_tag(5,0),true));
            uint64_t other=0,n=0; CHECK_I(tempo_worker_save(w,&other,&n),TEMPO_ERR_STATE);
            CHECK_I(tempo_worker_restore(w,token),TEMPO_ERR_STATE);
            if(mode==1) CHECK_I(tempo_worker_commit(w,tempo_tag(6,0),false),TEMPO_ERR_STATE);
            else {
                OK(tempo_worker_commit(w,tempo_tag(5,0),false));
                if(mode==2) CHECK_I(tempo_worker_commit(w,tempo_tag(4,0),true),TEMPO_ERR_TIME_REGRESSION);
                else { OK(tempo_worker_release(w,token)); CHECK_I(tempo_worker_release(w,token),TEMPO_ERR_STATE); }
            }
        }
        tempo_worker_free(w); CHECK_I(m.saved,m.released); tempo_plan_free(p);
    }
}
static int reject_commit(void *context,tempo_tag_t frontier)
{ (*(unsigned *)context)++; return TEMPO_ERR_IO; }
static void failed_commit_publishes_nothing(void)
{
    tempo_plan_t *p=rollback_plan("time_warp"); model models[3]={0};
    tempo_runtime_config_t cfg={TEMPO_V2_INIT(tempo_runtime_config_t),.end=20,.work_budget=1,.max_microsteps=32,.max_payload=128,.max_pending=128};
    tempo_runtime_t *r=tempo_runtime_new(p,&cfg); CHECK(r);
    for(unsigned i=0;i<3;i++) { models[i].kind=i; OK(tempo_runtime_bind(r,i,&adapter,&models[i])); }
    unsigned calls=0; tempo_commit_protocol_t protocol={TEMPO_V2_INIT(tempo_commit_protocol_t),.context=&calls,.commit=reject_commit};
    OK(tempo_speculation_set_commit_protocol(r,&protocol));
    CHECK_I(tempo_speculation_set_commit_protocol(r,&protocol),TEMPO_ERR_STATE);
    tempo_payload_t v={.type=TEMPO_TYPE_INT64,.scalar.i64=0}; OK(tempo_runtime_inject(r,0,0,tempo_tag(0,0),&v));
    tempo_timewarp_config_t c={TEMPO_V2_INIT(tempo_timewarp_config_t),.max_records=256,.max_frames=256,.max_bytes=1048576,.max_lead=20,.forward_batch=4};
    OK(tempo_runtime_start(r,tempo_timewarp_policy(),&c)); CHECK_I(tempo_runtime_run(r),TEMPO_ERR_IO);
    CHECK_U64(calls,1); CHECK_U64(tempo_runtime_committed_count(r),0); CHECK_U64(tempo_speculation_frontier(r).time,0);
    tempo_runtime_free(r); for(unsigned i=0;i<3;i++) CHECK_I(models[i].saved,models[i].released); tempo_plan_free(p);
}
int main(void) { RUN(worker_commit_contract); RUN(failed_commit_publishes_nothing); RUN(cascade); return TEST_RESULT(); }
