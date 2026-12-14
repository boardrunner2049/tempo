#include "tempo/wire_records.h"
#include "bytes.h"
#include <float.h>
#include <math.h>
#include <stdlib.h>
#include <string.h>
_Static_assert(sizeof(float)==4 && FLT_RADIX==2 && FLT_MANT_DIG==24 && FLT_MAX_EXP==128,"wire profile requires IEEE binary32");
_Static_assert(sizeof(double)==8 && DBL_MANT_DIG==53 && DBL_MAX_EXP==1024,"wire profile requires IEEE binary64");
static bool phase_valid(tempo_boundary_phase_t p) { return p==TEMPO_PRE_EVENT || p==TEMPO_CLOSED_BOUNDARY; }
static bool finite_tag(tempo_tag_t t) { return t.time!=TEMPO_TIME_NEVER && !t._pad; }
static void put_tag(uint8_t *p,tempo_tag_t tag) { put64(p,tag.time); put32(p+8,tag.microstep); }
static tempo_tag_t get_tag(const uint8_t *p) { return tempo_tag(get64(p),get32(p+8)); }
static int pack(const tempo_wire_message_t *envelope,tempo_wire_type_t type,const uint8_t *bytes,
                uint32_t size,uint32_t limit,tempo_wire_frame_t **out)
{
    if (!out) return TEMPO_ERR_INVALID_ARG;
    *out=NULL;
    if (!envelope || envelope->payload_size || envelope->payload || envelope->type!=type) return TEMPO_ERR_INVALID_ARG;
    tempo_wire_message_t m=*envelope; m.payload=bytes; m.payload_size=size;
    return tempo_wire_encode(&m,limit,out);
}
static int unpack(const tempo_wire_frame_t *f,tempo_wire_type_t type,uint32_t size,const tempo_wire_message_t **m)
{
    *m=tempo_wire_message(f);
    if (!*m) return TEMPO_ERR_INVALID_ARG;
    if ((*m)->type!=type) return TEMPO_ERR_TYPE_MISMATCH;
    if ((*m)->payload_size!=size) return TEMPO_ERR_IO;
    return TEMPO_OK;
}
#define PACK_BEGIN(record) do { if (!out) return TEMPO_ERR_INVALID_ARG; *out=NULL; if (!(record) || !envelope) return TEMPO_ERR_INVALID_ARG; } while (0)
#define UNPACK_BEGIN(record) do { if (!(record)) return TEMPO_ERR_INVALID_ARG; memset(record,0,sizeof(*(record))); } while (0)
int tempo_wire_pack_request(const tempo_wire_message_t *envelope,const tempo_time_request_t *r,uint32_t limit,tempo_wire_frame_t **out)
{
    PACK_BEGIN(r);
    if (!r->request_id || r->request_id!=envelope->request_id || !finite_tag(r->desired)) return TEMPO_ERR_INVALID_ARG;
    uint8_t bytes[12]; put_tag(bytes,r->desired); return pack(envelope,TEMPO_WIRE_TIME_REQUEST,bytes,sizeof(bytes),limit,out);
}
int tempo_wire_unpack_request(const tempo_wire_frame_t *f,tempo_time_request_t *r)
{
    UNPACK_BEGIN(r); const tempo_wire_message_t *m; int rc=unpack(f,TEMPO_WIRE_TIME_REQUEST,12,&m); if (rc<0) return rc;
    tempo_tag_t tag=get_tag(m->payload); if (!m->request_id || !finite_tag(tag)) return TEMPO_ERR_IO;
    *r=(tempo_time_request_t){.request_id=m->request_id,.desired=tag}; return TEMPO_OK;
}
int tempo_wire_pack_grant(const tempo_wire_message_t *envelope,const tempo_time_grant_t *g,uint32_t limit,tempo_wire_frame_t **out)
{
    PACK_BEGIN(g);
    if (g->provisional) return TEMPO_ERR_UNSUPPORTED;
    if (!g->request_id || g->request_id!=envelope->request_id || !finite_tag(g->allowed) || !phase_valid(g->phase)) return TEMPO_ERR_INVALID_ARG;
    uint8_t bytes[16]; put_tag(bytes,g->allowed); put32(bytes+12,g->phase);
    return pack(envelope,TEMPO_WIRE_TIME_GRANT,bytes,sizeof(bytes),limit,out);
}
int tempo_wire_unpack_grant(const tempo_wire_frame_t *f,tempo_time_grant_t *g)
{
    UNPACK_BEGIN(g); const tempo_wire_message_t *m; int rc=unpack(f,TEMPO_WIRE_TIME_GRANT,16,&m); if (rc<0) return rc;
    tempo_tag_t tag=get_tag(m->payload); tempo_boundary_phase_t phase=(tempo_boundary_phase_t)get32(m->payload+12);
    if (!m->request_id || !finite_tag(tag) || !phase_valid(phase)) return TEMPO_ERR_IO;
    *g=(tempo_time_grant_t){.request_id=m->request_id,.allowed=tag,.phase=phase}; return TEMPO_OK;
}
int tempo_wire_pack_reached(const tempo_wire_message_t *envelope,const tempo_step_result_t *r,uint32_t limit,tempo_wire_frame_t **out)
{
    PACK_BEGIN(r);
    if (!r->request_id || r->request_id!=envelope->request_id || !finite_tag(r->reached) || !phase_valid(r->phase) ||
        r->reason<TEMPO_TARGET_REACHED || r->reason>TEMPO_ERROR) return TEMPO_ERR_INVALID_ARG;
    uint8_t bytes[20]; put_tag(bytes,r->reached); put32(bytes+12,r->phase); put32(bytes+16,r->reason);
    return pack(envelope,TEMPO_WIRE_REACHED,bytes,sizeof(bytes),limit,out);
}
int tempo_wire_unpack_reached(const tempo_wire_frame_t *f,tempo_step_result_t *r)
{
    UNPACK_BEGIN(r); const tempo_wire_message_t *m; int rc=unpack(f,TEMPO_WIRE_REACHED,20,&m); if (rc<0) return rc;
    tempo_tag_t tag=get_tag(m->payload); tempo_boundary_phase_t phase=(tempo_boundary_phase_t)get32(m->payload+12);
    uint32_t reason=get32(m->payload+16);
    if (!m->request_id || !finite_tag(tag) || !phase_valid(phase) || reason>TEMPO_ERROR) return TEMPO_ERR_IO;
    *r=(tempo_step_result_t){.request_id=m->request_id,.reached=tag,.phase=phase,.reason=(tempo_stop_reason_t)reason}; return TEMPO_OK;
}
static bool bound_valid(const tempo_bound_t *b)
{
    if (b->known>1 || !phase_valid(b->phase) || b->tag._pad) return false;
    if (!b->known) return b->tag.time==0 && b->tag.microstep==0 && b->phase==TEMPO_PRE_EVENT;
    return b->tag.time!=TEMPO_TIME_NEVER || (b->tag.microstep==0 && b->phase==TEMPO_CLOSED_BOUNDARY);
}
int tempo_wire_pack_bound(const tempo_wire_message_t *envelope,const tempo_bound_t *b,uint32_t limit,tempo_wire_frame_t **out)
{
    PACK_BEGIN(b);
    if (!bound_valid(b) || envelope->covered_sequence>=envelope->sequence || b->epoch!=envelope->epoch || b->covered_sequence!=envelope->covered_sequence) return TEMPO_ERR_INVALID_ARG;
    uint8_t bytes[20]; put_tag(bytes,b->tag); put32(bytes+12,b->phase); put32(bytes+16,b->known);
    return pack(envelope,TEMPO_WIRE_BOUND_UPDATE,bytes,sizeof(bytes),limit,out);
}
int tempo_wire_unpack_bound(const tempo_wire_frame_t *f,tempo_bound_t *b)
{
    UNPACK_BEGIN(b); const tempo_wire_message_t *m; int rc=unpack(f,TEMPO_WIRE_BOUND_UPDATE,20,&m); if (rc<0) return rc;
    tempo_bound_t value={.tag=get_tag(m->payload),.phase=(tempo_boundary_phase_t)get32(m->payload+12),.known=get32(m->payload+16),
        .epoch=m->epoch,.covered_sequence=m->covered_sequence};
    if (!bound_valid(&value) || m->covered_sequence>=m->sequence) return TEMPO_ERR_IO;
    *b=value; return TEMPO_OK;
}
static bool caps_valid(const tempo_capabilities_v2_t *c)
{
    return c->abi_version==TEMPO_ABI_V2 && c->struct_size==sizeof(*c) && !(c->features&~((UINT64_C(1)<<17)-1)) &&
        c->resolution && c->resolution!=TEMPO_TIME_NEVER && c->period!=TEMPO_TIME_NEVER && c->phase!=TEMPO_TIME_NEVER &&
        c->fixed_step!=TEMPO_TIME_NEVER && (!c->period?c->phase==0:c->phase<c->period) &&
        (!c->period || c->period%c->resolution==0) && c->phase%c->resolution==0 && c->fixed_step%c->resolution==0;
}
int tempo_wire_pack_capabilities(const tempo_wire_message_t *envelope,const tempo_capabilities_v2_t *c,uint32_t limit,tempo_wire_frame_t **out)
{
    PACK_BEGIN(c); if (!caps_valid(c)) return TEMPO_ERR_INVALID_ARG;
    uint8_t bytes[40]; put64(bytes,c->features); put64(bytes+8,c->period); put64(bytes+16,c->phase);
    put64(bytes+24,c->resolution); put64(bytes+32,c->fixed_step);
    return pack(envelope,TEMPO_WIRE_CAPABILITIES,bytes,sizeof(bytes),limit,out);
}
int tempo_wire_unpack_capabilities(const tempo_wire_frame_t *f,tempo_capabilities_v2_t *c)
{
    UNPACK_BEGIN(c); const tempo_wire_message_t *m; int rc=unpack(f,TEMPO_WIRE_CAPABILITIES,40,&m); if (rc<0) return rc;
    tempo_capabilities_v2_t value={TEMPO_V2_INIT(tempo_capabilities_v2_t),.features=get64(m->payload),.period=get64(m->payload+8),
        .phase=get64(m->payload+16),.resolution=get64(m->payload+24),.fixed_step=get64(m->payload+32)};
    if (!caps_valid(&value)) return TEMPO_ERR_IO;
    *c=value; return TEMPO_OK;
}
static int event_valid(const tempo_message_t *e)
{
    if (e->trial || (e->flags&TEMPO_MESSAGE_PROVISIONAL)) return TEMPO_ERR_UNSUPPORTED;
    if (!e->instance || !e->epoch || !e->origin_sequence || !finite_tag(e->production) || !finite_tag(e->receive) ||
        tempo_tag_cmp(e->production,e->receive)>0 || tempo_tag_cmp(e->order.tag,e->receive) || e->order.tag._pad || e->order._reserved ||
        (e->flags&~(TEMPO_MESSAGE_TIMER|TEMPO_MESSAGE_ACTIVATION|TEMPO_MESSAGE_ROUTED)) || e->value.type<TEMPO_TYPE_BOOL || e->value.type>TEMPO_TYPE_BYTES)
        return TEMPO_ERR_INVALID_ARG;
    if (e->value.type==TEMPO_TYPE_BYTES) {
        if (e->value.size && !e->value.bytes) return TEMPO_ERR_INVALID_ARG;
    } else if (e->value.size || e->value.bytes ||
        (e->value.type==TEMPO_TYPE_FLOAT32 && !isfinite(e->value.scalar.f32)) ||
        (e->value.type==TEMPO_TYPE_FLOAT64 && !isfinite(e->value.scalar.f64))) return TEMPO_ERR_INVALID_ARG;
    return TEMPO_OK;
}
int tempo_wire_pack_event(const tempo_wire_message_t *envelope,const tempo_message_t *e,uint32_t limit,tempo_wire_frame_t **out)
{
    PACK_BEGIN(e); int rc=event_valid(e); if (rc<0) return rc;
    if (e->epoch!=envelope->epoch) return TEMPO_ERR_INVALID_ARG;
    if (limit>TEMPO_WIRE_MAX_PAYLOAD) return TEMPO_ERR_INVALID_ARG;
    if (limit<128 || e->value.size>limit-128) return TEMPO_ERR_OVERFLOW;
    uint32_t size=128+e->value.size; uint8_t *bytes=calloc(1,size); if (!bytes) return TEMPO_ERR_NO_MEMORY;
    put64(bytes,e->instance); put64(bytes+8,e->cause); /* trial bytes 16..23 remain zero */
    put64(bytes+24,e->epoch); put64(bytes+32,e->origin_sequence);
    put32(bytes+40,e->source); put32(bytes+44,e->destination); put32(bytes+48,e->source_port); put32(bytes+52,e->destination_port);
    put32(bytes+56,e->connection); put32(bytes+60,e->flags); put_tag(bytes+64,e->production); put_tag(bytes+76,e->receive);
    put32(bytes+88,e->order.source); put32(bytes+92,e->order.destination); put64(bytes+96,e->order.emission); put32(bytes+104,e->order.port);
    put32(bytes+108,e->value.type); uint64_t bits=0; uint32_t small=0;
    switch (e->value.type) {
    case TEMPO_TYPE_BOOL: bits=e->value.scalar.b?1:0; break;
    case TEMPO_TYPE_INT64: memcpy(&bits,&e->value.scalar.i64,8); break;
    case TEMPO_TYPE_FLOAT32: memcpy(&small,&e->value.scalar.f32,4); bits=small; break;
    case TEMPO_TYPE_FLOAT64: memcpy(&bits,&e->value.scalar.f64,8); break;
    case TEMPO_TYPE_BYTES: break;
    default: free(bytes); return TEMPO_ERR_INVALID_ARG;
    }
    put64(bytes+112,bits); put32(bytes+120,e->value.size);
    if (e->value.size) memcpy(bytes+128,e->value.bytes,e->value.size);
    rc=pack(envelope,TEMPO_WIRE_EVENT,bytes,size,limit,out); free(bytes); return rc;
}
int tempo_wire_unpack_event(const tempo_wire_frame_t *f,tempo_message_t *e)
{
    UNPACK_BEGIN(e); const tempo_wire_message_t *m=tempo_wire_message(f); if (!m) return TEMPO_ERR_INVALID_ARG;
    if (m->type!=TEMPO_WIRE_EVENT) return TEMPO_ERR_TYPE_MISMATCH;
    if (m->payload_size<128) return TEMPO_ERR_IO;
    const uint8_t *p=m->payload; uint32_t count=get32(p+120),type=get32(p+108); uint64_t bits=get64(p+112);
    if (count!=m->payload_size-128 || get32(p+124) || type>TEMPO_TYPE_BYTES) return TEMPO_ERR_IO;
    tempo_message_t value={.instance=get64(p),.cause=get64(p+8),.trial=get64(p+16),.epoch=get64(p+24),.origin_sequence=get64(p+32),
        .source=get32(p+40),.destination=get32(p+44),.source_port=get32(p+48),.destination_port=get32(p+52),
        .connection=get32(p+56),.flags=get32(p+60),.production=get_tag(p+64),.receive=get_tag(p+76),
        .order={.tag=get_tag(p+76),.source=get32(p+88),.destination=get32(p+92),.emission=get64(p+96),.port=get32(p+104)},
        .value={.type=(tempo_type_t)type,.size=count}};
    if (value.epoch!=m->epoch) return TEMPO_ERR_IO;
    switch (type) {
    case TEMPO_TYPE_BOOL: if (bits>1) return TEMPO_ERR_IO; value.value.scalar.b=bits!=0; break;
    case TEMPO_TYPE_INT64: memcpy(&value.value.scalar.i64,&bits,8); break;
    case TEMPO_TYPE_FLOAT32: {
        if (bits>UINT32_MAX) return TEMPO_ERR_IO;
        uint32_t small=(uint32_t)bits; memcpy(&value.value.scalar.f32,&small,4); break;
    }
    case TEMPO_TYPE_FLOAT64: memcpy(&value.value.scalar.f64,&bits,8); break;
    case TEMPO_TYPE_BYTES: if (bits) return TEMPO_ERR_IO; value.value.bytes=count?p+128:NULL; break;
    }
    int rc=event_valid(&value); if (rc<0) return rc==TEMPO_ERR_UNSUPPORTED?rc:TEMPO_ERR_IO;
    *e=value; return TEMPO_OK;
}
