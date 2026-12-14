#include "tempo/wire.h"
#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <unistd.h>

struct tempo_wire_frame {
    tempo_wire_message_t message;
    struct tempo_wire_frame *next;
    size_t size;
    bool queued;
    uint8_t bytes[];
};
struct tempo_wire_decoder {
    uint32_t limit;
    uint8_t header[TEMPO_WIRE_HEADER_SIZE];
    size_t used;
    tempo_wire_frame_t *frame;
    int failure;
    bool eof;
    char error[160];
};
struct tempo_wire_peer {
    int fd,failure;
    uint32_t limit;
    uint64_t queued,maximum;
    size_t offset;
    char name[128],error[320];
    tempo_wire_decoder_t *decoder;
    tempo_wire_frame_t *head,*tail;
};
static void put16(uint8_t *p,uint16_t v) { p[0]=(uint8_t)(v>>8); p[1]=(uint8_t)v; }
static void put32(uint8_t *p,uint32_t v) { for (unsigned i=0;i<4;i++) p[i]=(uint8_t)(v>>(24-8*i)); }
static void put64(uint8_t *p,uint64_t v) { for (unsigned i=0;i<8;i++) p[i]=(uint8_t)(v>>(56-8*i)); }
static uint16_t get16(const uint8_t *p) { return (uint16_t)((uint16_t)p[0]<<8|p[1]); }
static uint32_t get32(const uint8_t *p) { uint32_t v=0; for (unsigned i=0;i<4;i++) v=v<<8|p[i]; return v; }
static uint64_t get64(const uint8_t *p) { uint64_t v=0; for (unsigned i=0;i<8;i++) v=v<<8|p[i]; return v; }
static bool type_valid(uint32_t type) { return type>=TEMPO_WIRE_REGISTER && type<=TEMPO_WIRE_SHUTDOWN; }
static tempo_wire_frame_t *allocate(uint32_t payload)
{
    /* The protocol cap also bounds this sum on supported 32-bit hosts. */
    size_t size=TEMPO_WIRE_HEADER_SIZE+(size_t)payload;
    if (size>SIZE_MAX-sizeof(tempo_wire_frame_t)) return NULL;
    tempo_wire_frame_t *f=calloc(1,sizeof(*f)+size);
    if (f) f->size=size;
    return f;
}
int tempo_wire_encode(const tempo_wire_message_t *m,uint32_t limit,tempo_wire_frame_t **out)
{
    if (!out) return TEMPO_ERR_INVALID_ARG;
    *out=NULL;
    if (!m || m->abi_version!=TEMPO_ABI_V2 || m->struct_size!=sizeof(*m) || limit>TEMPO_WIRE_MAX_PAYLOAD)
        return TEMPO_ERR_INVALID_ARG;
    if (!type_valid(m->type)) return TEMPO_ERR_UNSUPPORTED;
    if (!m->epoch || !m->sequence || (m->payload_size && !m->payload)) return TEMPO_ERR_INVALID_ARG;
    if (m->payload_size>limit) return TEMPO_ERR_OVERFLOW;
    tempo_wire_frame_t *f=allocate(m->payload_size); if (!f) return TEMPO_ERR_NO_MEMORY;
    uint8_t *p=f->bytes;
    memcpy(p,"TMP1",4); put16(p+4,TEMPO_WIRE_VERSION); put16(p+6,TEMPO_WIRE_HEADER_SIZE);
    put32(p+8,m->payload_size); put16(p+12,(uint16_t)m->type);
    put64(p+16,m->epoch); put32(p+24,m->source); put32(p+28,m->destination); put32(p+32,m->origin);
    put64(p+40,m->sequence); put64(p+48,m->request_id); put64(p+56,m->covered_sequence);
    if (m->payload_size) memcpy(p+TEMPO_WIRE_HEADER_SIZE,m->payload,m->payload_size);
    f->message=*m; f->message.payload=m->payload_size?p+TEMPO_WIRE_HEADER_SIZE:NULL;
    *out=f; return TEMPO_OK;
}
const tempo_wire_message_t *tempo_wire_message(const tempo_wire_frame_t *f) { return f?&f->message:NULL; }
const uint8_t *tempo_wire_bytes(const tempo_wire_frame_t *f,size_t *size)
{ if (size) *size=f?f->size:0; return f?f->bytes:NULL; }
void tempo_wire_frame_free(tempo_wire_frame_t *f) { free(f); }
tempo_wire_decoder_t *tempo_wire_decoder_new(uint32_t limit)
{
    if (limit>TEMPO_WIRE_MAX_PAYLOAD) return NULL;
    tempo_wire_decoder_t *d=calloc(1,sizeof(*d)); if (d) d->limit=limit; return d;
}
void tempo_wire_decoder_free(tempo_wire_decoder_t *d) { if (d) { free(d->frame); free(d); } }
static int decode_fail(tempo_wire_decoder_t *d,int status,const char *message)
{
    d->failure=status; snprintf(d->error,sizeof(d->error),"%s",message); return status;
}
static int header(tempo_wire_decoder_t *d)
{
    const uint8_t *p=d->header;
    if (memcmp(p,"TMP1",4)) return decode_fail(d,TEMPO_ERR_IO,"invalid frame magic");
    if (get16(p+4)!=TEMPO_WIRE_VERSION || get16(p+6)!=TEMPO_WIRE_HEADER_SIZE)
        return decode_fail(d,TEMPO_ERR_UNSUPPORTED,"unsupported protocol version/header size");
    if (get16(p+14) || get32(p+36)) return decode_fail(d,TEMPO_ERR_UNSUPPORTED,"unknown frame flags/reserved fields");
    if (!type_valid(get16(p+12))) return decode_fail(d,TEMPO_ERR_UNSUPPORTED,"unknown message type");
    uint32_t n=get32(p+8);
    if (n>d->limit) return decode_fail(d,TEMPO_ERR_OVERFLOW,"payload exceeds configured limit");
    if (!get64(p+16) || !get64(p+40)) return decode_fail(d,TEMPO_ERR_IO,"zero epoch/origin sequence");
    d->frame=allocate(n);
    if (!d->frame) return decode_fail(d,TEMPO_ERR_NO_MEMORY,"cannot allocate bounded frame");
    memcpy(d->frame->bytes,p,TEMPO_WIRE_HEADER_SIZE);
    d->frame->message=(tempo_wire_message_t){TEMPO_V2_INIT(tempo_wire_message_t),
        .type=(tempo_wire_type_t)get16(p+12),.source=get32(p+24),.destination=get32(p+28),.origin=get32(p+32),
        .epoch=get64(p+16),.sequence=get64(p+40),.request_id=get64(p+48),.covered_sequence=get64(p+56),
        .payload_size=n,.payload=n?d->frame->bytes+TEMPO_WIRE_HEADER_SIZE:NULL};
    return TEMPO_OK;
}
int tempo_wire_feed(tempo_wire_decoder_t *d,const uint8_t *data,size_t size,size_t *consumed,tempo_wire_frame_t **out)
{
    if (out) *out=NULL;
    if (consumed) *consumed=0;
    if (!d || !out || !consumed || (size && !data)) return TEMPO_ERR_INVALID_ARG;
    if (d->failure) return d->failure;
    if (d->eof) return TEMPO_ERR_STATE;
    if (d->used<TEMPO_WIRE_HEADER_SIZE) {
        size_t n=TEMPO_WIRE_HEADER_SIZE-d->used; if (n>size) n=size;
        if (n) memcpy(d->header+d->used,data,n);
        d->used+=n; *consumed=n;
        if (d->used<TEMPO_WIRE_HEADER_SIZE) return TEMPO_WAITING;
        int rc=header(d); if (rc<0) return rc;
    }
    size_t n=d->frame->size-d->used;
    if (n>size-*consumed) n=size-*consumed;
    if (n) memcpy(d->frame->bytes+d->used,data+*consumed,n);
    d->used+=n; *consumed+=n;
    if (d->used!=d->frame->size) return TEMPO_WAITING;
    *out=d->frame; d->frame=NULL; d->used=0; return TEMPO_PROGRESSED;
}
int tempo_wire_eof(tempo_wire_decoder_t *d)
{
    if (!d) return TEMPO_ERR_INVALID_ARG;
    if (d->failure) return d->failure;
    if (d->used) return decode_fail(d,TEMPO_ERR_IO,"EOF within incomplete frame");
    d->eof=true; return TEMPO_COMPLETE;
}
const char *tempo_wire_decoder_error(const tempo_wire_decoder_t *d) { return d?d->error:"invalid decoder"; }
static int peer_fail(tempo_wire_peer_t *p,int status,const char *operation,const char *detail)
{
    if (!p->failure) {
        p->failure=status;
        snprintf(p->error,sizeof(p->error),"endpoint '%s': %s: %s",p->name,operation,detail);
    }
    return p->failure;
}
int tempo_wire_peer_new(const tempo_wire_peer_config_t *cfg,tempo_wire_peer_t **out)
{
    if (!out) return TEMPO_ERR_INVALID_ARG;
    *out=NULL;
    if (!cfg || cfg->abi_version!=TEMPO_ABI_V2 || cfg->struct_size!=sizeof(*cfg) || cfg->fd<0 ||
        !cfg->name || !*cfg->name || strlen(cfg->name)>127 || cfg->max_payload>TEMPO_WIRE_MAX_PAYLOAD ||
        cfg->max_queued_bytes<TEMPO_WIRE_HEADER_SIZE) return TEMPO_ERR_INVALID_ARG;
    int flags=fcntl(cfg->fd,F_GETFL); if (flags<0) return TEMPO_ERR_IO;
    tempo_wire_peer_t *p=calloc(1,sizeof(*p)); if (!p) return TEMPO_ERR_NO_MEMORY;
    p->decoder=tempo_wire_decoder_new(cfg->max_payload);
    if (!p->decoder) { free(p); return TEMPO_ERR_NO_MEMORY; }
    if (fcntl(cfg->fd,F_SETFL,flags|O_NONBLOCK)<0) { tempo_wire_decoder_free(p->decoder); free(p); return TEMPO_ERR_IO; }
    p->fd=cfg->fd; p->limit=cfg->max_payload; p->maximum=cfg->max_queued_bytes;
    memcpy(p->name,cfg->name,strlen(cfg->name)+1); *out=p; return TEMPO_OK;
}
void tempo_wire_peer_free(tempo_wire_peer_t *p)
{
    if (!p) return;
    while (p->head) { tempo_wire_frame_t *next=p->head->next; free(p->head); p->head=next; }
    tempo_wire_decoder_free(p->decoder); close(p->fd); free(p);
}
int tempo_wire_send(tempo_wire_peer_t *p,tempo_wire_frame_t *f)
{
    if (!p || !f) return TEMPO_ERR_INVALID_ARG;
    if (p->failure) return p->failure;
    if (f->queued) return TEMPO_ERR_STATE;
    if (f->message.payload_size>p->limit || f->size>p->maximum-p->queued) return TEMPO_ERR_OVERFLOW;
    f->queued=true;
    if (p->tail) p->tail->next=f; else p->head=f;
    p->tail=f; p->queued+=f->size; return TEMPO_OK;
}
int tempo_wire_flush(tempo_wire_peer_t *p,size_t budget)
{
    if (!p || !budget) return TEMPO_ERR_INVALID_ARG;
    if (p->failure) return p->failure;
    bool progressed=false;
    while (p->head && budget) {
        tempo_wire_frame_t *f=p->head; size_t n=f->size-p->offset; if (n>budget) n=budget;
        ssize_t written=send(p->fd,f->bytes+p->offset,n,MSG_NOSIGNAL);
        if (written<0) {
            if (errno==EAGAIN || errno==EWOULDBLOCK || errno==EINTR) return progressed?TEMPO_PROGRESSED:TEMPO_WAITING;
            return peer_fail(p,TEMPO_ERR_IO,"write frame",strerror(errno));
        }
        if (!written) return peer_fail(p,TEMPO_ERR_IO,"write frame","zero-byte stream write");
        progressed=true; p->offset+=(size_t)written; budget-=(size_t)written;
        /* Retained allocation is charged until the complete frame is freed. */
        if (p->offset==f->size) {
            p->queued-=f->size; p->head=f->next; if (!p->head) p->tail=NULL;
            p->offset=0; free(f);
        }
    }
    return p->head?TEMPO_PROGRESSED:TEMPO_COMPLETE;
}
int tempo_wire_receive(tempo_wire_peer_t *p,size_t budget,tempo_wire_frame_t **out)
{
    if (out) *out=NULL;
    if (!p || !budget || !out) return TEMPO_ERR_INVALID_ARG;
    if (p->failure) return p->failure;
    if (p->decoder->eof) return TEMPO_COMPLETE;
    uint8_t buffer[4096];
    while (budget) {
        tempo_wire_decoder_t *d=p->decoder;
        size_t n=(d->frame?d->frame->size:TEMPO_WIRE_HEADER_SIZE)-d->used;
        if (n>sizeof(buffer)) n=sizeof(buffer);
        if (n>budget) n=budget;
        ssize_t received=recv(p->fd,buffer,n,0);
        if (received<0) {
            if (errno==EAGAIN || errno==EWOULDBLOCK || errno==EINTR) return TEMPO_WAITING;
            return peer_fail(p,TEMPO_ERR_IO,"read frame",strerror(errno));
        }
        if (!received) {
            int rc=tempo_wire_eof(d);
            return rc<0?peer_fail(p,rc,"read EOF",tempo_wire_decoder_error(d)):rc;
        }
        size_t used=0; int rc=tempo_wire_feed(d,buffer,(size_t)received,&used,out);
        if (rc<0) return peer_fail(p,rc,"decode frame",tempo_wire_decoder_error(d));
        budget-=(size_t)received;
        if (rc==TEMPO_PROGRESSED) return rc;
    }
    return TEMPO_WAITING;
}
uint64_t tempo_wire_queued_bytes(const tempo_wire_peer_t *p) { return p?p->queued:0; }
const char *tempo_wire_peer_error(const tempo_wire_peer_t *p) { return p?p->error:"invalid endpoint"; }
