#include "tempo/tempo.h"
#include "tempo_test.h"
#include <math.h>
#define OK(x) CHECK_I((x),TEMPO_OK)
static tempo_wire_message_t envelope(void)
{
    return (tempo_wire_message_t){TEMPO_V2_INIT(tempo_wire_message_t),.type=TEMPO_WIRE_OUTPUT_BATCH,
        .source=1,.origin=1,.destination=0,.epoch=17,.sequence=2,.request_id=42};
}
static tempo_wire_frame_t *fragment(tempo_wire_frame_t *f)
{
    size_t size,used; const uint8_t *bytes=tempo_wire_bytes(f,&size);
    tempo_wire_decoder_t *d=tempo_wire_decoder_new(4096); tempo_wire_frame_t *result=NULL;
    for (size_t i=0;i<size;i++) {
        CHECK_I(tempo_wire_feed(d,bytes+i,1,&used,&result),i+1==size?TEMPO_PROGRESSED:TEMPO_WAITING);
        CHECK_U64(used,1);
    }
    tempo_wire_decoder_free(d); tempo_wire_frame_free(f); return result;
}
static tempo_wire_frame_t *mutate(const tempo_wire_frame_t *f,uint32_t offset,uint8_t byte,int delta)
{
    tempo_wire_message_t m=*tempo_wire_message(f); uint8_t bytes[1024]={0}; CHECK(m.payload_size+1<=sizeof(bytes));
    memcpy(bytes,m.payload,m.payload_size); bytes[offset]=byte; m.payload=bytes; m.payload_size=(uint32_t)((int)m.payload_size+delta);
    tempo_wire_frame_t *changed=NULL; OK(tempo_wire_encode(&m,4096,&changed)); return changed;
}
static void round_trip(void)
{
    uint8_t bytes[]={0,255,3}; tempo_worker_effect_t e[6]={0}; const tempo_worker_effect_t *ptr[6];
    for (unsigned i=0;i<6;i++) {
        e[i]=(tempo_worker_effect_t){.kind=TEMPO_WORKER_EMIT,.port=i,.production={7300000,9},.receive={7300000,9}};
        ptr[i]=&e[i];
    }
    e[0].value.type=TEMPO_TYPE_BOOL; e[0].value.scalar.b=true;
    e[1].value.type=TEMPO_TYPE_INT64; e[1].value.scalar.i64=INT64_MIN;
    e[2].value.type=TEMPO_TYPE_FLOAT32; e[2].value.scalar.f32=-0.0f;
    e[3].kind=TEMPO_WORKER_VALUE; e[3].value.type=TEMPO_TYPE_FLOAT64; e[3].value.scalar.f64=1.25;
    e[4].value=(tempo_payload_t){.type=TEMPO_TYPE_BYTES,.bytes=bytes,.size=3};
    e[5]=e[4]; e[5].kind=TEMPO_WORKER_TIMER; e[5].receive.microstep++;
    tempo_wire_message_t m=envelope(); tempo_wire_frame_t *f=NULL;
    OK(tempo_wire_pack_effects(&m,ptr,6,4096,&f)); memset(bytes,8,sizeof(bytes)); f=fragment(f);
    tempo_wire_effects_t *batch=NULL; OK(tempo_wire_unpack_effects(f,6,&batch)); CHECK_U64(tempo_wire_effects_count(batch),6);
    tempo_worker_effect_t out;
    for (unsigned i=0;i<6;i++) { OK(tempo_wire_effect_at(batch,i,&out)); CHECK_I(out.kind,e[i].kind); CHECK_U64(out.port,e[i].port); CHECK_U64(out.production.time,7300000); CHECK_U64(out.production.microstep,9); }
    OK(tempo_wire_effect_at(batch,0,&out)); CHECK(out.value.scalar.b);
    OK(tempo_wire_effect_at(batch,1,&out)); CHECK(out.value.scalar.i64==INT64_MIN);
    OK(tempo_wire_effect_at(batch,2,&out)); CHECK(signbit(out.value.scalar.f32));
    OK(tempo_wire_effect_at(batch,3,&out)); CHECK_F(out.value.scalar.f64,1.25,0);
    for (unsigned i=4;i<6;i++) { OK(tempo_wire_effect_at(batch,i,&out)); CHECK_U64(out.value.bytes[1],255); CHECK_U64(out.value.size,3); }
    CHECK_I(tempo_wire_effect_at(batch,6,&out),TEMPO_ERR_INVALID_ARG); CHECK_U64(out.port,0);
    tempo_wire_effects_free(batch); batch=NULL;
    CHECK_I(tempo_wire_unpack_effects(f,5,&batch),TEMPO_ERR_OVERFLOW); CHECK(!batch);
    tempo_wire_frame_free(f);
    OK(tempo_wire_pack_effects(&m,NULL,0,8,&f)); OK(tempo_wire_unpack_effects(f,0,&batch)); CHECK_U64(tempo_wire_effects_count(batch),0);
    tempo_wire_effects_free(batch); tempo_wire_frame_free(f);
}
static void malformed(void)
{
    tempo_worker_effect_t e={.kind=TEMPO_WORKER_EMIT,.production={1,0},.receive={1,0},.value={.type=TEMPO_TYPE_FLOAT64,.scalar.f64=1}};
    const tempo_worker_effect_t *ptr[]={&e,&e}; tempo_wire_message_t m=envelope(); tempo_wire_frame_t *f=NULL;
    OK(tempo_wire_pack_effects(&m,ptr,2,4096,&f));
    const struct {uint32_t offset;uint8_t byte;int delta;} cases[]={
        {0,255,0}, /* malicious count */ {7,1,0}, /* reserved batch bits */
        {8,255,0}, /* unknown kind */ {64+55,1,0}, /* malformed LAST record */
        {8+39,255,0}, /* invalid variable length */ {8+32,255,0}, /* type */
        {0,0,1}, /* trailing byte */ {0,0,-1}, /* truncation */
    };
    for (unsigned i=0;i<sizeof(cases)/sizeof(*cases);i++) {
        tempo_wire_frame_t *bad=mutate(f,cases[i].offset,cases[i].byte,cases[i].delta); tempo_wire_effects_t *batch=NULL;
        CHECK(tempo_wire_unpack_effects(bad,100,&batch)<0); CHECK(!batch); tempo_wire_frame_free(bad);
    }
    tempo_wire_frame_t *high=mutate(f,8+40,0x7f,0),*nan=mutate(high,8+41,0xf8,0);
    tempo_wire_effects_t *invalid=NULL; CHECK_I(tempo_wire_unpack_effects(nan,2,&invalid),TEMPO_ERR_IO); CHECK(!invalid);
    tempo_wire_frame_free(high); tempo_wire_frame_free(nan);
    tempo_wire_frame_free(f); f=NULL;
    e.value.scalar.f64=NAN; CHECK_I(tempo_wire_pack_effects(&m,ptr,2,4096,&f),TEMPO_ERR_INVALID_ARG); CHECK(!f);
    e.value.scalar.f64=1; e.receive.microstep=1; CHECK_I(tempo_wire_pack_effects(&m,ptr,2,4096,&f),TEMPO_ERR_INVALID_ARG);
    e.receive=e.production; CHECK_I(tempo_wire_pack_effects(&m,ptr,2,119,&f),TEMPO_ERR_OVERFLOW);
    e.kind=TEMPO_WORKER_TIMER; e.receive.time=0; CHECK_I(tempo_wire_pack_effects(&m,ptr,2,4096,&f),TEMPO_ERR_INVALID_ARG);
}
static void golden(void)
{
    tempo_worker_effect_t e={.kind=TEMPO_WORKER_EMIT,.port=2,
        .production={UINT64_C(0x0102030405060708),0x01020304},.receive={UINT64_C(0x0102030405060708),0x01020304},
        .value={.type=TEMPO_TYPE_INT64,.scalar.i64=-2}};
    const tempo_worker_effect_t *ptr[]={&e}; tempo_wire_message_t m=envelope(); tempo_wire_frame_t *f=NULL;
    OK(tempo_wire_pack_effects(&m,ptr,1,64,&f));
    const uint8_t expected[64]={[3]=1,[11]=1,[15]=2,
        [16]=1,[17]=2,[18]=3,[19]=4,[20]=5,[21]=6,[22]=7,[23]=8,
        [24]=1,[25]=2,[26]=3,[27]=4,[28]=1,[29]=2,[30]=3,[31]=4,
        [32]=5,[33]=6,[34]=7,[35]=8,[36]=1,[37]=2,[38]=3,[39]=4,
        [43]=1,[48]=255,[49]=255,[50]=255,[51]=255,[52]=255,[53]=255,[54]=255,[55]=254};
    const tempo_wire_message_t *actual=tempo_wire_message(f); CHECK_U64(actual->payload_size,sizeof(expected));
    CHECK(!memcmp(actual->payload,expected,sizeof(expected))); tempo_wire_frame_free(f);
}
static void coverage(void)
{
    tempo_request_ledger_config_t cfg={TEMPO_V2_INIT(tempo_request_ledger_config_t),.worker=1,.authority=0,.epoch=17,.receive_window=16,.max_records=16,.max_bytes=4096};
    tempo_request_ledger_t *l=tempo_request_ledger_new(&cfg); CHECK(l);
    tempo_wire_message_t m=envelope(); tempo_wire_frame_t *f=NULL;
    m.type=TEMPO_WIRE_TIME_REQUEST; m.sequence=1; tempo_time_request_t req={.request_id=42,.desired={10000000,0}};
    OK(tempo_wire_pack_request(&m,&req,4096,&f)); OK(tempo_request_ledger_request(l,f)); tempo_wire_frame_free(f);
    tempo_time_grant_t grant={.request_id=42,.allowed={8000000,0},.phase=TEMPO_PRE_EVENT};
    OK(tempo_request_ledger_authorize(l,tempo_tag(0,0),&grant));
    m.type=TEMPO_WIRE_REACHED; m.sequence=3; m.covered_sequence=2;
    tempo_step_result_t result={.request_id=42,.reached={7300000,0},.phase=TEMPO_PRE_EVENT,.reason=TEMPO_EVENT},actual;
    OK(tempo_wire_pack_reached(&m,&result,4096,&f)); OK(tempo_request_ledger_reached(l,f)); tempo_wire_frame_free(f);
    CHECK_I(tempo_request_ledger_ready(l,&actual),TEMPO_WAITING);
    m=envelope(); tempo_worker_effect_t e={.kind=TEMPO_WORKER_EMIT,.production={7300000,0},.receive={7300000,0},.value={.type=TEMPO_TYPE_FLOAT64,.scalar.f64=1}};
    const tempo_worker_effect_t *ptr[]={&e,&e}; OK(tempo_wire_pack_effects(&m,ptr,2,4096,&f));
    tempo_wire_effects_t *batch=NULL; OK(tempo_request_ledger_prepare_outputs(l,f,2,&batch)); CHECK_U64(tempo_wire_effects_count(batch),2);
    tempo_wire_frame_free(f); /* view borrows ledger-owned copy, not caller's frame */
    OK(tempo_wire_effect_at(batch,1,&e)); CHECK_F(e.value.scalar.f64,1,0); tempo_wire_effects_free(batch);
    CHECK_I(tempo_request_ledger_ready(l,&actual),TEMPO_WAITING);
    OK(tempo_request_ledger_registered(l,2)); OK(tempo_request_ledger_ready(l,&actual)); CHECK_U64(actual.reached.time,7300000);
    OK(tempo_wire_pack_effects(&m,ptr,2,4096,&f)); batch=NULL;
    CHECK_I(tempo_request_ledger_prepare_outputs(l,f,2,&batch),TEMPO_COORD_DUPLICATE); CHECK(!batch);
    tempo_wire_frame_free(f);
    OK(tempo_request_ledger_accept(l,42)); tempo_request_ledger_free(l);
    /* A malformed semantic tail cannot acknowledge its valid prefix. */
    l=tempo_request_ledger_new(&cfg); CHECK(l); m=envelope(); m.type=TEMPO_WIRE_TIME_REQUEST; m.sequence=1;
    OK(tempo_wire_pack_request(&m,&req,4096,&f)); OK(tempo_request_ledger_request(l,f)); tempo_wire_frame_free(f);
    OK(tempo_request_ledger_authorize(l,tempo_tag(0,0),&grant));
    tempo_worker_effect_t late=e; late.production.time=late.receive.time=8000001;
    const tempo_worker_effect_t *invalid[]={&e,&late}; m=envelope();
    OK(tempo_wire_pack_effects(&m,invalid,2,4096,&f)); batch=NULL;
    CHECK_I(tempo_request_ledger_prepare_outputs(l,f,2,&batch),TEMPO_ERR_PARTICIPANT); CHECK(!batch);
    CHECK_U64(tempo_request_ledger_prefix(l),1); CHECK(tempo_request_ledger_ready(l,&actual)<0);
    tempo_wire_frame_free(f); tempo_request_ledger_free(l);
}
int main(void) { RUN(round_trip); RUN(malformed); RUN(golden); RUN(coverage); return TEST_RESULT(); }
