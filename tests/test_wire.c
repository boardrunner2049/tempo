#define _POSIX_C_SOURCE 200809L
#include "tempo/wire_records.h"
#include "tempo_test.h"
#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <signal.h>
#include <sys/socket.h>
#include <sys/wait.h>
#include <netinet/in.h>
#include <unistd.h>
#define OK(call) CHECK_I((call),TEMPO_OK)
static tempo_wire_message_t message(const uint8_t *payload,uint32_t size)
{
    return (tempo_wire_message_t){TEMPO_V2_INIT(tempo_wire_message_t),.type=TEMPO_WIRE_EVENT,
        .source=0x01020304,.destination=0x05060708,.origin=0x090a0b0c,
        .epoch=0x1112131415161718,.sequence=0x2122232425262728,.request_id=0x3132333435363738,
        .covered_sequence=0x4142434445464748,.payload_size=size,.payload=payload};
}
static void golden_and_fragmentation(void)
{
    uint8_t payload[]={0,255,127}; tempo_wire_message_t m=message(payload,3);
    tempo_wire_frame_t *f=NULL; OK(tempo_wire_encode(&m,3,&f)); if (!f) return;
    const uint8_t expected[]={
        'T','M','P','1',0,2,0,64,0,0,0,3,0,10,0,0,
        0x11,0x12,0x13,0x14,0x15,0x16,0x17,0x18,
        1,2,3,4,5,6,7,8,9,10,11,12,0,0,0,0,
        0x21,0x22,0x23,0x24,0x25,0x26,0x27,0x28,
        0x31,0x32,0x33,0x34,0x35,0x36,0x37,0x38,
        0x41,0x42,0x43,0x44,0x45,0x46,0x47,0x48,0,255,127};
    size_t size=0; const uint8_t *bytes=tempo_wire_bytes(f,&size);
    CHECK_U64(size,sizeof(expected)); CHECK(!memcmp(bytes,expected,sizeof(expected)));
    payload[0]=99; CHECK_U64(tempo_wire_message(f)->payload[0],0);
    for (size_t split=0;split<=size;split++) {
        tempo_wire_decoder_t *d=tempo_wire_decoder_new(3); CHECK(d); if (!d) break;
        tempo_wire_frame_t *copy=NULL; size_t consumed=0;
        CHECK_I(tempo_wire_feed(d,bytes,split,&consumed,&copy),split==size?TEMPO_PROGRESSED:TEMPO_WAITING);
        CHECK_U64(consumed,split);
        if (split<size) { CHECK(!copy); CHECK_I(tempo_wire_feed(d,bytes+split,size-split,&consumed,&copy),TEMPO_PROGRESSED); CHECK_U64(consumed,size-split); }
        CHECK(copy);
        if (copy) {
            const tempo_wire_message_t *v=tempo_wire_message(copy);
            CHECK_U64(v->epoch,m.epoch); CHECK_U64(v->sequence,m.sequence); CHECK_U64(v->origin,m.origin);
            CHECK_U64(v->source,m.source); CHECK_U64(v->destination,m.destination); CHECK_U64(v->request_id,m.request_id);
            CHECK_U64(v->covered_sequence,m.covered_sequence); CHECK(!memcmp(v->payload,expected+64,3));
            CHECK(!memcmp(tempo_wire_bytes(copy,NULL),expected,sizeof(expected)));
        }
        CHECK_I(tempo_wire_eof(d),TEMPO_COMPLETE); CHECK_I(tempo_wire_eof(d),TEMPO_COMPLETE);
        tempo_wire_frame_free(copy); tempo_wire_decoder_free(d);
    }
    tempo_wire_decoder_t *d=tempo_wire_decoder_new(3); tempo_wire_frame_t *copy=NULL;
    for (size_t i=0;i<size;i++) { size_t used; CHECK_I(tempo_wire_feed(d,bytes+i,1,&used,&copy),i+1==size?TEMPO_PROGRESSED:TEMPO_WAITING); CHECK_U64(used,1); }
    tempo_wire_frame_free(copy); tempo_wire_decoder_free(d);
    uint8_t joined[134]; memcpy(joined,bytes,size); memcpy(joined+size,bytes,size);
    d=tempo_wire_decoder_new(3); size_t used=0;
    CHECK_I(tempo_wire_feed(d,joined,sizeof(joined),&used,&copy),TEMPO_PROGRESSED); CHECK_U64(used,size); tempo_wire_frame_free(copy);
    CHECK_I(tempo_wire_feed(d,joined+used,sizeof(joined)-used,&used,&copy),TEMPO_PROGRESSED); CHECK_U64(used,size);
    tempo_wire_frame_free(copy); tempo_wire_decoder_free(d); tempo_wire_frame_free(f);
}
static void validation_and_eof(void)
{
    for (unsigned type=TEMPO_WIRE_REGISTER;type<=TEMPO_WIRE_SHUTDOWN;type++) {
        tempo_wire_message_t m=message(NULL,0); m.type=(tempo_wire_type_t)type;
        tempo_wire_frame_t *f=NULL,*decoded=NULL; OK(tempo_wire_encode(&m,0,&f)); if (!f) continue;
        size_t size,used; const uint8_t *bytes=tempo_wire_bytes(f,&size);
        tempo_wire_decoder_t *d=tempo_wire_decoder_new(0);
        CHECK_I(tempo_wire_feed(d,bytes,size,&used,&decoded),TEMPO_PROGRESSED);
        CHECK(decoded); if (decoded) { CHECK_I(tempo_wire_message(decoded)->type,type); CHECK(!tempo_wire_message(decoded)->payload); }
        tempo_wire_frame_free(decoded); tempo_wire_decoder_free(d); tempo_wire_frame_free(f);
    }
    uint8_t payload[]={1,2,3}; tempo_wire_message_t m=message(payload,3); tempo_wire_frame_t *f=NULL;
    CHECK_I(tempo_wire_encode(&m,2,&f),TEMPO_ERR_OVERFLOW); CHECK(!f);
    m.payload=NULL; CHECK_I(tempo_wire_encode(&m,3,&f),TEMPO_ERR_INVALID_ARG); m.payload=payload;
    m.type=(tempo_wire_type_t)264; CHECK_I(tempo_wire_encode(&m,3,&f),TEMPO_ERR_UNSUPPORTED); m.type=TEMPO_WIRE_EVENT;
    m.sequence=0; CHECK_I(tempo_wire_encode(&m,3,&f),TEMPO_ERR_INVALID_ARG); m.sequence=1;
    OK(tempo_wire_encode(&m,3,&f)); if (!f) return;
    size_t size; const uint8_t *bytes=tempo_wire_bytes(f,&size);
    const unsigned offsets[]={0,5,7,12,14,36,8};
    for (unsigned i=0;i<sizeof(offsets)/sizeof(offsets[0]);i++) {
        uint8_t bad[64]; memcpy(bad,bytes,64); bad[offsets[i]]=255;
        tempo_wire_decoder_t *d=tempo_wire_decoder_new(3); size_t used=0; tempo_wire_frame_t *copy=NULL;
        int rc=tempo_wire_feed(d,bad,sizeof(bad),&used,&copy); CHECK(rc<0); CHECK(!copy); CHECK_U64(used,64);
        CHECK(*tempo_wire_decoder_error(d)); CHECK_I(tempo_wire_feed(d,bytes,size,&used,&copy),rc);
        CHECK_U64(used,0); CHECK_I(tempo_wire_eof(d),rc); tempo_wire_decoder_free(d);
    }
    for (size_t length=1;length<size;length++) {
        tempo_wire_decoder_t *d=tempo_wire_decoder_new(3); size_t used=0; tempo_wire_frame_t *copy=NULL;
        CHECK_I(tempo_wire_feed(d,bytes,length,&used,&copy),TEMPO_WAITING);
        CHECK_I(tempo_wire_eof(d),TEMPO_ERR_IO); CHECK(strstr(tempo_wire_decoder_error(d),"incomplete"));
        tempo_wire_decoder_free(d);
    }
    tempo_wire_decoder_t *d=tempo_wire_decoder_new(3); tempo_wire_frame_t *copy=NULL; size_t used=0;
    CHECK_I(tempo_wire_feed(d,NULL,0,&used,&copy),TEMPO_WAITING); CHECK_U64(used,0);
    CHECK_I(tempo_wire_eof(d),TEMPO_COMPLETE); CHECK_I(tempo_wire_feed(d,bytes,size,&used,&copy),TEMPO_ERR_STATE);
    tempo_wire_decoder_free(d); tempo_wire_frame_free(f);
    CHECK(!tempo_wire_decoder_new(TEMPO_WIRE_MAX_PAYLOAD+1));
}
static tempo_wire_peer_t *peer(int fd,const char *name,uint32_t limit,uint64_t queued)
{
    tempo_wire_peer_config_t cfg={TEMPO_V2_INIT(tempo_wire_peer_config_t),.fd=fd,.name=name,.max_payload=limit,.max_queued_bytes=queued};
    tempo_wire_peer_t *p=NULL; OK(tempo_wire_peer_new(&cfg,&p)); return p;
}
static void queue_and_stream_failure(void)
{
    int sockets[2]; CHECK_I(socketpair(AF_UNIX,SOCK_STREAM,0,sockets),0);
    tempo_wire_peer_t *p=peer(sockets[0],"limited-worker",0,64);
    tempo_wire_message_t m=message(NULL,0); tempo_wire_frame_t *first=NULL,*second=NULL;
    OK(tempo_wire_encode(&m,0,&first)); OK(tempo_wire_encode(&m,0,&second));
    OK(tempo_wire_send(p,first)); CHECK_I(tempo_wire_send(p,second),TEMPO_ERR_OVERFLOW); CHECK_U64(tempo_wire_queued_bytes(p),64);
    CHECK_I(tempo_wire_flush(p,1),TEMPO_PROGRESSED); CHECK_U64(tempo_wire_queued_bytes(p),64);
    CHECK_I(tempo_wire_flush(p,63),TEMPO_COMPLETE); CHECK_U64(tempo_wire_queued_bytes(p),0);
    OK(tempo_wire_send(p,second)); CHECK_I(tempo_wire_flush(p,128),TEMPO_COMPLETE);
    uint8_t data[128]; CHECK_I(recv(sockets[1],data,sizeof(data),MSG_WAITALL),128);
    tempo_wire_frame_t *received=NULL; CHECK_I(tempo_wire_receive(p,128,&received),TEMPO_WAITING); CHECK(!received);
    CHECK_I(shutdown(sockets[1],SHUT_WR),0); CHECK_I(tempo_wire_receive(p,128,&received),TEMPO_COMPLETE);
    OK(tempo_wire_encode(&m,0,&first)); OK(tempo_wire_send(p,first)); CHECK_I(tempo_wire_flush(p,128),TEMPO_COMPLETE);
    CHECK_I(recv(sockets[1],data,64,MSG_WAITALL),64); /* Read half-close still permits writes. */
    close(sockets[1]); OK(tempo_wire_encode(&m,0,&first)); OK(tempo_wire_send(p,first));
    CHECK_I(tempo_wire_flush(p,128),TEMPO_ERR_IO); CHECK(strstr(tempo_wire_peer_error(p),"limited-worker")); CHECK(strstr(tempo_wire_peer_error(p),"write frame"));
    CHECK_I(tempo_wire_receive(p,128,&received),TEMPO_ERR_IO); tempo_wire_peer_free(p);
    CHECK_I(fcntl(sockets[0],F_GETFD),-1); CHECK_I(errno,EBADF);
    CHECK_I(socketpair(AF_UNIX,SOCK_STREAM,0,sockets),0); p=peer(sockets[0],"truncated-worker",0,64);
    CHECK_I(send(sockets[1],data,17,0),17); close(sockets[1]);
    CHECK_I(tempo_wire_receive(p,128,&received),TEMPO_ERR_IO); CHECK(strstr(tempo_wire_peer_error(p),"truncated-worker"));
    CHECK(strstr(tempo_wire_peer_error(p),"incomplete")); tempo_wire_peer_free(p);
}
static void backpressure(void)
{
    int sockets[2]; CHECK_I(socketpair(AF_UNIX,SOCK_STREAM,0,sockets),0);
    int small=4096; CHECK_I(setsockopt(sockets[0],SOL_SOCKET,SO_SNDBUF,&small,sizeof(small)),0);
    const uint32_t length=1024*1024; uint8_t *data=malloc(length); CHECK(data); if (!data) return;
    for (uint32_t i=0;i<length;i++) data[i]=(uint8_t)i;
    tempo_wire_peer_t *from=peer(sockets[0],"sender",length,length+64),*to=peer(sockets[1],"receiver",length,64);
    tempo_wire_message_t m=message(data,length); tempo_wire_frame_t *f=NULL,*received=NULL;
    OK(tempo_wire_encode(&m,length,&f)); OK(tempo_wire_send(from,f));
    CHECK_I(tempo_wire_flush(from,length+64),TEMPO_PROGRESSED);
    CHECK_I(tempo_wire_flush(from,length+64),TEMPO_WAITING); CHECK_U64(tempo_wire_queued_bytes(from),length+64);
    unsigned iterations=0;
    while (!received && iterations++<10000) {
        CHECK(tempo_wire_flush(from,4096)>=0);
        CHECK(tempo_wire_receive(to,4093,&received)>=0);
    }
    CHECK(received); if (received) { CHECK_U64(tempo_wire_message(received)->payload_size,length); CHECK(!memcmp(tempo_wire_message(received)->payload,data,length)); }
    CHECK_U64(tempo_wire_queued_bytes(from),0); tempo_wire_frame_free(received);
    tempo_wire_peer_free(from); tempo_wire_peer_free(to); free(data);
}
/* Real loopback TCP/process handshake. Deliberately tiny IO budgets fragment
 * every header; request, grant and reached remain distinct envelopes. */
static int transfer(tempo_wire_peer_t *p,int fd,tempo_wire_frame_t **frame)
{
    for (unsigned i=0;i<5000;i++) {
        if (tempo_wire_flush(p,7)<0) return -1;
        int rc=tempo_wire_receive(p,11,frame);
        if (rc==TEMPO_PROGRESSED) return 0;
        if (rc!=TEMPO_WAITING) return -1;
        struct pollfd wait={.fd=fd,.events=POLLIN}; poll(&wait,1,1);
    }
    return -1;
}
static void tcp_process(void)
{
    int listener=socket(AF_INET,SOCK_STREAM,0); CHECK(listener>=0); if (listener<0) return;
    struct sockaddr_in address={.sin_family=AF_INET,.sin_addr.s_addr=htonl(INADDR_LOOPBACK)};
    CHECK_I(bind(listener,(struct sockaddr *)&address,sizeof(address)),0); CHECK_I(listen(listener,1),0);
    socklen_t size=sizeof(address); CHECK_I(getsockname(listener,(struct sockaddr *)&address,&size),0);
    pid_t child=fork(); CHECK(child>=0); if (child<0) { close(listener); return; }
    if (!child) {
        close(listener); int fd=socket(AF_INET,SOCK_STREAM,0); if (fd<0 || connect(fd,(struct sockaddr *)&address,sizeof(address))) _exit(2);
        tempo_wire_peer_t *p=peer(fd,"worker",20,256); if (!p) _exit(3);
        tempo_wire_message_t m=message(NULL,0);
        tempo_time_request_t request={.request_id=42,.desired={10000000,0}};
        m.type=TEMPO_WIRE_TIME_REQUEST; m.epoch=17; m.sequence=1; m.request_id=42; m.source=m.origin=1; m.destination=0;
        tempo_wire_frame_t *f=NULL,*reply=NULL;
        if (tempo_wire_pack_request(&m,&request,20,&f)<0 || tempo_wire_send(p,f)<0 || transfer(p,fd,&reply)) _exit(4);
        tempo_time_grant_t grant;
        if (tempo_wire_unpack_grant(reply,&grant)<0 || grant.request_id!=42 || grant.allowed.time!=8000000) _exit(5);
        tempo_wire_frame_free(reply); m.type=TEMPO_WIRE_REACHED; m.sequence=2;
        tempo_step_result_t reached={.request_id=42,.reached={7300000,0},.phase=TEMPO_PRE_EVENT,.reason=TEMPO_EVENT};
        if (tempo_wire_pack_reached(&m,&reached,20,&f)<0 || tempo_wire_send(p,f)<0) _exit(6);
        for (unsigned i=0;tempo_wire_queued_bytes(p) && i<10000;i++) if (tempo_wire_flush(p,3)<0) _exit(7);
        if (tempo_wire_queued_bytes(p)) _exit(8);
        tempo_wire_peer_free(p); _exit(0);
    }
    struct pollfd ready={.fd=listener,.events=POLLIN};
    if (poll(&ready,1,5000)!=1) { CHECK(false); kill(child,SIGKILL); waitpid(child,NULL,0); close(listener); return; }
    int fd=accept(listener,NULL,NULL); close(listener); CHECK(fd>=0);
    if (fd<0) { kill(child,SIGKILL); waitpid(child,NULL,0); return; }
    tempo_wire_peer_t *p=peer(fd,"coordinator",20,256); tempo_wire_frame_t *received=NULL;
    int rc=transfer(p,fd,&received); CHECK_I(rc,0);
    if (!rc) {
        tempo_time_request_t request; OK(tempo_wire_unpack_request(received,&request));
        CHECK_U64(tempo_wire_message(received)->epoch,17); CHECK_U64(request.request_id,42); CHECK_U64(request.desired.time,10000000);
        tempo_time_grant_t allowed={.request_id=42,.allowed={8000000,0},.phase=TEMPO_PRE_EVENT};
        tempo_wire_message_t m=message(NULL,0);
        m.type=TEMPO_WIRE_TIME_GRANT; m.epoch=17; m.request_id=42; m.sequence=1; m.source=m.origin=0; m.destination=1;
        tempo_wire_frame_free(received); received=NULL; tempo_wire_frame_t *grant=NULL;
        OK(tempo_wire_pack_grant(&m,&allowed,20,&grant)); OK(tempo_wire_send(p,grant));
        rc=transfer(p,fd,&received); CHECK_I(rc,0);
        if (!rc) { tempo_step_result_t reached; OK(tempo_wire_unpack_reached(received,&reached)); CHECK_U64(reached.request_id,42); CHECK_U64(tempo_wire_message(received)->sequence,2); CHECK_U64(reached.reached.time,7300000); CHECK_I(reached.reason,TEMPO_EVENT); }
    }
    tempo_wire_frame_free(received); tempo_wire_peer_free(p);
    if (rc) kill(child,SIGKILL);
    int status=0; CHECK_I(waitpid(child,&status,0),child); CHECK(WIFEXITED(status)); if (WIFEXITED(status)) CHECK_I(WEXITSTATUS(status),0);
}
int main(void)
{
    RUN(golden_and_fragmentation); RUN(validation_and_eof); RUN(queue_and_stream_failure); RUN(backpressure); RUN(tcp_process);
    return TEST_RESULT();
}
