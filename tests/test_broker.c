#define _POSIX_C_SOURCE 200809L
#include "tempo/tempo.h"
#include "tempo_test.h"
#include <poll.h>
#include <signal.h>
#include <sys/socket.h>
#include <sys/wait.h>
#include <netinet/in.h>
#include <time.h>
#include <unistd.h>
#define OK(call) CHECK_I((call),TEMPO_OK)
static tempo_wire_peer_t *wire(int fd,const char *name)
{
    tempo_wire_peer_config_t cfg={TEMPO_V2_INIT(tempo_wire_peer_config_t),.fd=fd,.name=name,.max_payload=256,.max_queued_bytes=4096};
    tempo_wire_peer_t *p=NULL; OK(tempo_wire_peer_new(&cfg,&p)); return p;
}
static void pair(int fds[2])
{
    int listener=socket(AF_INET,SOCK_STREAM,0); CHECK(listener>=0);
    struct sockaddr_in addr={.sin_family=AF_INET,.sin_addr.s_addr=htonl(INADDR_LOOPBACK)};
    OK(bind(listener,(struct sockaddr *)&addr,sizeof(addr))); OK(listen(listener,1)); socklen_t len=sizeof(addr);
    OK(getsockname(listener,(struct sockaddr *)&addr,&len)); fds[0]=socket(AF_INET,SOCK_STREAM,0); CHECK(fds[0]>=0);
    OK(connect(fds[0],(struct sockaddr *)&addr,sizeof(addr))); fds[1]=accept(listener,NULL,NULL); CHECK(fds[1]>=0); close(listener);
}
static uint64_t milliseconds(void)
{
    struct timespec now; clock_gettime(CLOCK_MONOTONIC,&now); return (uint64_t)now.tv_sec*1000+(uint64_t)now.tv_nsec/1000000;
}
static void pause_io(void) { struct timespec delay={.tv_nsec=100000}; nanosleep(&delay,NULL); }
static tempo_wire_message_t envelope(uint32_t source,uint32_t destination,tempo_wire_type_t type,uint64_t sequence)
{
    return (tempo_wire_message_t){TEMPO_V2_INIT(tempo_wire_message_t),.type=type,.source=source,.origin=source,
        .destination=destination,.epoch=17,.sequence=sequence,.request_id=source+40};
}
static int send_empty(tempo_wire_peer_t *p,tempo_wire_message_t m)
{
    tempo_wire_frame_t *f=NULL; int rc=tempo_wire_encode(&m,256,&f);
    if (rc==TEMPO_OK) rc=tempo_wire_send(p,f);
    if (rc<0) tempo_wire_frame_free(f);
    return rc;
}
static void add(tempo_broker_t *b,int fd,uint32_t endpoint,tempo_broker_peer_role_t role)
{
    tempo_wire_peer_config_t cfg={TEMPO_V2_INIT(tempo_wire_peer_config_t),.fd=fd,.name="test-peer",.max_payload=256,.max_queued_bytes=320};
    uint32_t index; OK(tempo_broker_add_peer(b,endpoint,role,&cfg,&index)); OK(tempo_broker_add_route(b,endpoint,index));
}
static int all_fds[5][2]; static unsigned edges;
static void retain(const int *fds,unsigned count)
{
    for (unsigned i=0;i<edges;i++) for (unsigned j=0;j<2;j++) {
        bool keep=false; for (unsigned k=0;k<count;k++) keep|=all_fds[i][j]==fds[k];
        if (!keep) close(all_fds[i][j]);
    }
}
static void broker_child(bool nested,unsigned which)
{
    uint32_t id=which?10+which:10;
    tempo_broker_config_t cfg={TEMPO_V2_INIT(tempo_broker_config_t),.id=id,.authority=0,.epoch=17,.max_peers=3,.max_routes=8};
    tempo_broker_t *b=tempo_broker_new(&cfg); if (!b) _exit(20);
    int own[3]; unsigned count;
    if (!which) {
        own[0]=all_fds[0][1]; own[1]=all_fds[1][0]; own[2]=all_fds[2][0]; count=3;
        retain(own,count); add(b,own[0],0,TEMPO_BROKER_COORDINATOR);
        add(b,own[1],nested?11:1,nested?TEMPO_BROKER_CHILD:TEMPO_BROKER_WORKER);
        add(b,own[2],nested?12:2,nested?TEMPO_BROKER_CHILD:TEMPO_BROKER_WORKER);
        if (nested) { OK(tempo_broker_add_route(b,1,1)); OK(tempo_broker_add_route(b,2,2)); }
    } else {
        own[0]=all_fds[which][1]; own[1]=all_fds[which+2][0]; count=2; retain(own,count);
        add(b,own[0],10,TEMPO_BROKER_PARENT); add(b,own[1],which,TEMPO_BROKER_WORKER);
    }
    if (tempo_test_failures || tempo_broker_start(b)<0) _exit(21);
    uint64_t deadline=milliseconds()+10000; int rc=TEMPO_WAITING;
    while (milliseconds()<deadline) { rc=tempo_broker_progress(b,1,5+which); if (rc<0 || rc==TEMPO_COMPLETE) break; pause_io(); }
    if (rc!=TEMPO_COMPLETE) fprintf(stderr,"broker failure: %s (status %d)\n",tempo_broker_error(b),rc);
    tempo_broker_free(b); _exit(rc==TEMPO_COMPLETE?0:22);
}
static void worker_child(bool nested,unsigned id)
{
    int fd=all_fds[nested?id+2:id][1]; retain(&fd,1); tempo_wire_peer_t *p=wire(fd,"worker"); if (!p) _exit(30);
    tempo_wire_message_t m=envelope(id,0,TEMPO_WIRE_TIME_REQUEST,1);
    tempo_time_request_t request={.request_id=id+40,.desired={10000000,0}};
    tempo_wire_frame_t *f=NULL;
    if (id==1) { tempo_wire_message_t stale=m; stale.epoch=16; if (tempo_wire_pack_request(&stale,&request,256,&f)<0 || tempo_wire_send(p,f)<0) _exit(31); }
    for (unsigned duplicate=0;duplicate<2;duplicate++) if (tempo_wire_pack_request(&m,&request,256,&f)<0 || tempo_wire_send(p,f)<0) _exit(32);
    unsigned echoes=0,grants=0; bool finished=false,shutdown=false; uint64_t deadline=milliseconds()+10000;
    while (milliseconds()<deadline) {
        if (tempo_wire_flush(p,9)<0) break;
        f=NULL; int rc=tempo_wire_receive(p,7,&f); if (rc<0 || rc==TEMPO_COMPLETE) break;
        if (f) {
            const tempo_wire_message_t *received=tempo_wire_message(f);
            if (received->type==TEMPO_WIRE_TIME_GRANT) {
                tempo_time_grant_t grant;
                if (tempo_wire_unpack_grant(f,&grant)<0 || grant.request_id!=id+40 || grant.allowed.time!=8000000 || grants++) _exit(33);
                for (unsigned copy=0;copy<2;copy++) {
                    tempo_message_t event={.instance=id*100+copy+1,.epoch=17,.origin_sequence=copy+1,.source=id,.destination=id,
                        .connection=TEMPO_ID_ANY,.production={7300000,0},.receive={7300000,1},
                        .order={.tag={7300000,1},.source=id,.destination=id,.emission=copy},
                        .value={.type=TEMPO_TYPE_INT64,.scalar.i64=21}};
                    m=envelope(id,0,TEMPO_WIRE_EVENT,copy+2); tempo_wire_frame_t *output=NULL;
                    if (tempo_wire_pack_event(&m,&event,256,&output)<0 || tempo_wire_send(p,output)<0) _exit(34);
                }
                tempo_step_result_t reached={.request_id=id+40,.reached={7300000,0},.phase=TEMPO_PRE_EVENT,.reason=TEMPO_EVENT};
                m=envelope(id,0,TEMPO_WIRE_REACHED,4); m.covered_sequence=3; tempo_wire_frame_t *output=NULL;
                if (tempo_wire_pack_reached(&m,&reached,256,&output)<0 || tempo_wire_send(p,output)<0) _exit(35);
            } else if (received->type==TEMPO_WIRE_EVENT) {
                tempo_message_t event;
                if (tempo_wire_unpack_event(f,&event)<0 || event.instance!=id*100+echoes+1 || event.value.scalar.i64!=21 || received->origin!=id || received->sequence!=echoes+2) _exit(36);
                echoes++;
            } else if (received->type==TEMPO_WIRE_SHUTDOWN && echoes==2 && finished) shutdown=true;
            else _exit(37);
            tempo_wire_frame_free(f);
        }
        if (echoes==2 && !finished) { m=envelope(id,0,TEMPO_WIRE_FINISHED,5); if (send_empty(p,m)<0) _exit(38); finished=true; }
        if (shutdown && !tempo_wire_queued_bytes(p)) { tempo_wire_peer_free(p); _exit(0); }
        pause_io();
    }
    fprintf(stderr,"worker %u incomplete: %s echoes=%u\n",id,tempo_wire_peer_error(p),echoes); tempo_wire_peer_free(p); _exit(39);
}
typedef struct { uint64_t instance; tempo_semantic_key_t key; tempo_tag_t production; int64_t value; } normalized;
static void hierarchy(bool nested,normalized output[4])
{
    edges=nested?5:3; for (unsigned i=0;i<edges;i++) pair(all_fds[i]);
    pid_t children[5]; unsigned n=0;
    for (unsigned b=0;b<(nested?3u:1u);b++) { pid_t child=fork(); CHECK(child>=0); if (!child) broker_child(nested,b); children[n++]=child; }
    for (unsigned id=1;id<=2;id++) { pid_t child=fork(); CHECK(child>=0); if (!child) worker_child(nested,id); children[n++]=child; }
    int fd=all_fds[0][0]; retain(&fd,1); tempo_wire_peer_t *p=wire(fd,"authority");
    unsigned requested[3]={0},events[3]={0},reached[3]={0},finished[3]={0};
    uint64_t authority_sequence=0,deadline=milliseconds()+10000;
    while (milliseconds()<deadline && finished[1]+finished[2]<2) {
        CHECK(tempo_wire_flush(p,13)>=0); tempo_wire_frame_t *f=NULL; int rc=tempo_wire_receive(p,17,&f);
        if (rc<0 || rc==TEMPO_COMPLETE) { CHECK(false); break; }
        if (f) {
            tempo_wire_message_t m=*tempo_wire_message(f); unsigned id=m.origin;
            CHECK(id==1 || id==2); if (id<1 || id>2) { tempo_wire_frame_free(f); break; }
            CHECK_U64(m.epoch,17); CHECK_U64(m.destination,0);
            if (m.type==TEMPO_WIRE_TIME_REQUEST) {
                tempo_time_request_t request; OK(tempo_wire_unpack_request(f,&request)); CHECK_U64(request.desired.time,10000000);
                if (!requested[id]++) {
                    tempo_time_grant_t grant={.request_id=request.request_id,.allowed={8000000,0},.phase=TEMPO_PRE_EVENT};
                    tempo_wire_message_t response=envelope(0,id,TEMPO_WIRE_TIME_GRANT,++authority_sequence); response.request_id=request.request_id;
                    tempo_wire_frame_t *reply=NULL; OK(tempo_wire_pack_grant(&response,&grant,256,&reply)); OK(tempo_wire_send(p,reply));
                }
            } else if (m.type==TEMPO_WIRE_EVENT) {
                tempo_message_t event; OK(tempo_wire_unpack_event(f,&event)); unsigned count=events[id]++;
                CHECK(count<2); if (count<2) output[(id-1)*2+count]=(normalized){event.instance,event.order,event.production,event.value.scalar.i64};
                /* Authority-routed echo preserves producer metadata and every payload byte. */
                m.destination=id; tempo_wire_frame_t *reply=NULL; OK(tempo_wire_encode(&m,256,&reply)); OK(tempo_wire_send(p,reply));
            } else if (m.type==TEMPO_WIRE_REACHED) {
                tempo_step_result_t result; OK(tempo_wire_unpack_reached(f,&result)); CHECK_U64(events[id],2);
                CHECK_U64(result.reached.time,7300000); CHECK_U64(m.covered_sequence,3); reached[id]++;
            } else if (m.type==TEMPO_WIRE_FINISHED) { CHECK_U64(reached[id],1); CHECK_U64(events[id],2); finished[id]++; }
            else CHECK(false);
            tempo_wire_frame_free(f);
        }
        pause_io();
    }
    CHECK_U64(finished[1]+finished[2],2); CHECK_U64(requested[1],2); CHECK_U64(requested[2],2);
    const uint32_t destinations[]={1,2,11,12,10};
    for (unsigned i=0;i<5;i++) {
        if (!nested && (destinations[i]==11 || destinations[i]==12)) continue;
        tempo_wire_message_t shutdown=envelope(0,destinations[i],TEMPO_WIRE_SHUTDOWN,++authority_sequence);
        OK(send_empty(p,shutdown));
    }
    deadline=milliseconds()+5000;
    while (tempo_wire_queued_bytes(p) && milliseconds()<deadline) { CHECK(tempo_wire_flush(p,11)>=0); pause_io(); }
    CHECK_U64(tempo_wire_queued_bytes(p),0);
    for (unsigned i=0;i<n;i++) {
        int status=0; pid_t done=0; deadline=milliseconds()+5000;
        while (milliseconds()<deadline && (done=waitpid(children[i],&status,WNOHANG))==0) pause_io();
        if (!done) { kill(children[i],SIGKILL); waitpid(children[i],&status,0); CHECK(false); }
        CHECK(WIFEXITED(status)); if (WIFEXITED(status)) CHECK_I(WEXITSTATUS(status),0);
    }
    tempo_wire_peer_free(p);
}
static void failures(void)
{
    for (unsigned mode=0;mode<6;mode++) {
        int a[2],w[2]; CHECK_I(socketpair(AF_UNIX,SOCK_STREAM,0,a),0); CHECK_I(socketpair(AF_UNIX,SOCK_STREAM,0,w),0);
        tempo_broker_config_t cfg={TEMPO_V2_INIT(tempo_broker_config_t),.id=10,.authority=0,.epoch=17,.max_peers=2,.max_routes=2};
        tempo_broker_t *b=tempo_broker_new(&cfg);
        if (mode==4) {
            tempo_wire_peer_config_t limit={TEMPO_V2_INIT(tempo_wire_peer_config_t),.fd=a[1],.name="small-authority",.max_payload=256,.max_queued_bytes=64};
            uint32_t index; OK(tempo_broker_add_peer(b,0,TEMPO_BROKER_COORDINATOR,&limit,&index)); OK(tempo_broker_add_route(b,0,index));
        } else add(b,a[1],0,TEMPO_BROKER_COORDINATOR);
        add(b,w[1],1,TEMPO_BROKER_WORKER); OK(tempo_broker_start(b));
        tempo_wire_peer_t *p=wire(mode==2?a[0]:w[0],"bad-worker");
        if (mode==0) { tempo_wire_peer_free(p); p=NULL; }
        else { tempo_wire_message_t m=envelope(mode==2?0:1,mode==2?99:0,TEMPO_WIRE_FINISHED,1); if (mode==1) m.epoch=18; if (mode==3) m.destination=2;
            const uint8_t byte=42; if (mode==4) { m.payload=&byte; m.payload_size=1; }
            if (mode==5) m.origin=2;
            OK(send_empty(p,m)); CHECK_I(tempo_wire_flush(p,256),TEMPO_COMPLETE); }
        int rc=0; for (unsigned i=0;i<100 && rc>=0;i++) rc=tempo_broker_progress(b,2,256);
        CHECK(rc<0); CHECK(strstr(tempo_broker_error(b),"broker 10"));
        CHECK(strstr(tempo_broker_error(b),mode==0?"exited":mode==1?"future epoch":mode==2?"no forward route":mode==3?"authority":mode==4?"cannot fit":"does not own origin"));
        CHECK_I(tempo_broker_progress(b,1,1),rc); tempo_broker_free(b); tempo_wire_peer_free(p);
        close(mode==2?w[0]:a[0]);
    }
}
int main(void)
{
    normalized flat[4]={0},nested[4]={0}; hierarchy(false,flat); hierarchy(true,nested);
    for (unsigned i=0;i<4;i++) { CHECK_U64(flat[i].instance,nested[i].instance); CHECK_I(tempo_semantic_key_compare(&flat[i].key,&nested[i].key),0); CHECK_I(tempo_tag_cmp(flat[i].production,nested[i].production),0); CHECK_I(flat[i].value,nested[i].value); }
    RUN(failures); return TEST_RESULT();
}
