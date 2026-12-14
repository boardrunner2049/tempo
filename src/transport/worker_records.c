#include "tempo/worker_wire.h"
#include "bytes.h"
#include "payload.h"
#include <stdlib.h>
#define BATCH_HEADER TEMPO_WIRE_EFFECT_BATCH_HEADER_SIZE
#define EFFECT_HEADER TEMPO_WIRE_EFFECT_HEADER_SIZE
struct tempo_wire_effects {
    const tempo_wire_frame_t *frame;
    uint32_t count;
    uint32_t offsets[];
};
static bool valid(const tempo_worker_effect_t *e)
{
    return e && (e->kind==TEMPO_WORKER_EMIT || e->kind==TEMPO_WORKER_TIMER || e->kind==TEMPO_WORKER_VALUE) &&
        e->port!=TEMPO_ID_ANY && e->production.time!=TEMPO_TIME_NEVER && e->receive.time!=TEMPO_TIME_NEVER &&
        !e->production._pad && !e->receive._pad && tempo_tag_cmp(e->receive,e->production)>=0 &&
        (e->kind==TEMPO_WORKER_TIMER || !tempo_tag_cmp(e->receive,e->production)) && payload_valid(&e->value);
}
int tempo_wire_pack_effects(const tempo_wire_message_t *m,const tempo_worker_effect_t *const *effects,
                            uint32_t count,uint32_t limit,tempo_wire_frame_t **out)
{
    if (!out) return TEMPO_ERR_INVALID_ARG;
    *out=NULL;
    if (!m || m->type!=TEMPO_WIRE_OUTPUT_BATCH || !m->request_id || m->payload || m->payload_size ||
        (count && !effects) || limit>TEMPO_WIRE_MAX_PAYLOAD) return TEMPO_ERR_INVALID_ARG;
    if (limit<BATCH_HEADER || count>(limit-BATCH_HEADER)/EFFECT_HEADER) return TEMPO_ERR_OVERFLOW;
    uint32_t size=BATCH_HEADER;
    for (uint32_t i=0;i<count;i++) {
        if (!valid(effects[i])) return TEMPO_ERR_INVALID_ARG;
        if (EFFECT_HEADER>limit-size || effects[i]->value.size>limit-size-EFFECT_HEADER) return TEMPO_ERR_OVERFLOW;
        size+=EFFECT_HEADER+effects[i]->value.size;
    }
    uint8_t *bytes=calloc(1,size); if (!bytes) return TEMPO_ERR_NO_MEMORY;
    put32(bytes,count); uint32_t offset=BATCH_HEADER;
    for (uint32_t i=0;i<count;i++) {
        const tempo_worker_effect_t *e=effects[i]; uint8_t *p=bytes+offset;
        put32(p,e->kind); put32(p+4,e->port); put64(p+8,e->production.time); put32(p+16,e->production.microstep);
        put64(p+20,e->receive.time); put32(p+28,e->receive.microstep); put32(p+32,e->value.type);
        put32(p+36,e->value.size); put64(p+40,payload_bits(&e->value));
        if (e->value.size) memcpy(p+EFFECT_HEADER,e->value.bytes,e->value.size);
        offset+=EFFECT_HEADER+e->value.size;
    }
    tempo_wire_message_t envelope=*m; envelope.payload=bytes; envelope.payload_size=size;
    int rc=tempo_wire_encode(&envelope,limit,out); free(bytes); return rc;
}
static int decode(const tempo_wire_message_t *m,uint32_t offset,tempo_worker_effect_t *out,uint32_t *next)
{
    if (offset>m->payload_size || m->payload_size-offset<EFFECT_HEADER) return TEMPO_ERR_IO;
    const uint8_t *p=m->payload+offset; uint32_t size=get32(p+36);
    if (size>m->payload_size-offset-EFFECT_HEADER || get64(p+48)) return TEMPO_ERR_IO;
    tempo_worker_effect_t e={.kind=(tempo_worker_effect_kind_t)get32(p),.port=get32(p+4),
        .production={get64(p+8),get32(p+16)},.receive={get64(p+20),get32(p+28)}};
    if (payload_decode(get32(p+32),get64(p+40),size,p+EFFECT_HEADER,&e.value)<0 || !valid(&e)) return TEMPO_ERR_IO;
    *out=e; *next=offset+EFFECT_HEADER+size; return TEMPO_OK;
}
int tempo_wire_unpack_effects(const tempo_wire_frame_t *frame,uint32_t maximum,tempo_wire_effects_t **out)
{
    if (!out) return TEMPO_ERR_INVALID_ARG;
    *out=NULL; const tempo_wire_message_t *m=tempo_wire_message(frame);
    if (!m) return TEMPO_ERR_INVALID_ARG;
    if (m->type!=TEMPO_WIRE_OUTPUT_BATCH) return TEMPO_ERR_TYPE_MISMATCH;
    if (!m->request_id || m->payload_size<BATCH_HEADER || get32(m->payload+4)) return TEMPO_ERR_IO;
    uint32_t count=get32(m->payload);
    if (count>(m->payload_size-BATCH_HEADER)/EFFECT_HEADER) return TEMPO_ERR_IO;
    if (count>maximum) return TEMPO_ERR_OVERFLOW;
    /* Wire cap bounds count, allocation arithmetic and subsequent offset sums. */
    tempo_wire_effects_t *batch=malloc(sizeof(*batch)+(size_t)count*sizeof(uint32_t));
    if (!batch) return TEMPO_ERR_NO_MEMORY;
    batch->frame=frame; batch->count=count;
    uint32_t offset=BATCH_HEADER;
    for (uint32_t i=0;i<count;i++) {
        batch->offsets[i]=offset; tempo_worker_effect_t e;
        int rc=decode(m,offset,&e,&offset); if (rc<0) { free(batch); return rc; }
    }
    if (offset!=m->payload_size) { free(batch); return TEMPO_ERR_IO; }
    *out=batch; return TEMPO_OK;
}
uint32_t tempo_wire_effects_count(const tempo_wire_effects_t *b) { return b?b->count:0; }
int tempo_wire_effect_at(const tempo_wire_effects_t *b,uint32_t index,tempo_worker_effect_t *out)
{
    if (!out) return TEMPO_ERR_INVALID_ARG;
    memset(out,0,sizeof(*out)); if (!b || index>=b->count) return TEMPO_ERR_INVALID_ARG;
    uint32_t next; return decode(tempo_wire_message(b->frame),b->offsets[index],out,&next);
}
void tempo_wire_effects_free(tempo_wire_effects_t *b) { free(b); }
