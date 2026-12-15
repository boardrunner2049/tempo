#include "tempo/tempo.h"
#include "tempo_test.h"
#include <float.h>
#include <math.h>
#define OK(call) CHECK_I((call),TEMPO_OK)
static tempo_wire_message_t envelope(tempo_wire_type_t type)
{
    return (tempo_wire_message_t){TEMPO_V2_INIT(tempo_wire_message_t),.type=type,
        .epoch=17,.source=1,.destination=2,.origin=1,.sequence=9,.request_id=42,.covered_sequence=7};
}
static tempo_wire_frame_t *transmit(tempo_wire_frame_t *f)
{
    if (!f) { CHECK(false); return NULL; }
    tempo_wire_decoder_t *d=tempo_wire_decoder_new(4096); size_t size,used;
    const uint8_t *p=tempo_wire_bytes(f,&size); tempo_wire_frame_t *received=NULL;
    for (size_t i=0;i<size;i++) {
        CHECK_I(tempo_wire_feed(d,p+i,1,&used,&received),i+1==size?TEMPO_PROGRESSED:TEMPO_WAITING); CHECK_U64(used,1);
    }
    tempo_wire_frame_free(f); tempo_wire_decoder_free(d); return received;
}
static tempo_wire_frame_t *mutate(const tempo_wire_frame_t *f,uint32_t offset,uint8_t byte,int length_delta)
{
    tempo_wire_message_t m=*tempo_wire_message(f);
    uint8_t buffer[512]={0}; CHECK(m.payload_size+1<=sizeof(buffer)); memcpy(buffer,m.payload,m.payload_size);
    buffer[offset]=byte; m.payload=buffer; m.payload_size=(uint32_t)((int)m.payload_size+length_delta);
    tempo_wire_frame_t *changed=NULL; OK(tempo_wire_encode(&m,4096,&changed)); return changed;
}
static void time_controls(void)
{
    tempo_wire_frame_t *f=NULL; tempo_wire_message_t m=envelope(TEMPO_WIRE_TIME_REQUEST);
    tempo_time_request_t request={.request_id=42,.desired={10000000,9}},decoded_request;
    OK(tempo_wire_pack_request(&m,&request,12,&f)); f=transmit(f);
    OK(tempo_wire_unpack_request(f,&decoded_request)); CHECK_U64(decoded_request.request_id,42);
    CHECK_U64(decoded_request.desired.time,10000000); CHECK_U64(decoded_request.desired.microstep,9);
    tempo_wire_frame_t *bad=mutate(f,0,0,1); CHECK_I(tempo_wire_unpack_request(bad,&decoded_request),TEMPO_ERR_IO); CHECK_U64(decoded_request.request_id,0);
    tempo_wire_frame_free(bad); tempo_wire_frame_free(f); f=NULL;
    m.type=TEMPO_WIRE_TIME_GRANT; tempo_time_grant_t grant={.request_id=42,.allowed={8000000,0},.phase=TEMPO_PRE_EVENT},decoded_grant;
    OK(tempo_wire_pack_grant(&m,&grant,16,&f)); f=transmit(f); OK(tempo_wire_unpack_grant(f,&decoded_grant));
    CHECK_U64(decoded_grant.allowed.time,8000000); CHECK_U64(decoded_grant.request_id,42); CHECK_I(decoded_grant.phase,TEMPO_PRE_EVENT);
    bad=mutate(f,15,7,0); CHECK_I(tempo_wire_unpack_grant(bad,&decoded_grant),TEMPO_ERR_IO); CHECK_U64(decoded_grant.request_id,0);
    tempo_wire_frame_free(bad); tempo_wire_frame_free(f); f=NULL;
    grant.provisional=1; CHECK_I(tempo_wire_pack_grant(&m,&grant,16,&f),TEMPO_ERR_UNSUPPORTED); CHECK(!f);
    grant.provisional=0; grant.request_id=41; CHECK_I(tempo_wire_pack_grant(&m,&grant,16,&f),TEMPO_ERR_INVALID_ARG);
    m.type=TEMPO_WIRE_REACHED; tempo_step_result_t reached={.request_id=42,.reached={7300000,3},.phase=TEMPO_PRE_EVENT,.reason=TEMPO_EVENT},decoded;
    OK(tempo_wire_pack_reached(&m,&reached,20,&f)); f=transmit(f); OK(tempo_wire_unpack_reached(f,&decoded));
    CHECK_U64(decoded.reached.time,7300000); CHECK_U64(decoded.reached.microstep,3); CHECK_I(decoded.reason,TEMPO_EVENT);
    CHECK_U64(decoded.request_id,42); CHECK_I(tempo_wire_unpack_grant(f,&decoded_grant),TEMPO_ERR_TYPE_MISMATCH);
    bad=mutate(f,19,255,0); CHECK_I(tempo_wire_unpack_reached(bad,&decoded),TEMPO_ERR_IO); CHECK_U64(decoded.request_id,0);
    tempo_wire_frame_free(bad); tempo_wire_frame_free(f); f=NULL;
    reached.reached.time=TEMPO_TIME_NEVER; CHECK_I(tempo_wire_pack_reached(&m,&reached,20,&f),TEMPO_ERR_INVALID_ARG);
}
static void bounds_and_capabilities(void)
{
    tempo_wire_message_t m=envelope(TEMPO_WIRE_BOUND_UPDATE); tempo_wire_frame_t *f=NULL;
    for (unsigned phase=0;phase<2;phase++) {
        tempo_bound_t b={.epoch=17,.covered_sequence=7,.known=1,.tag={8000000,UINT32_MAX},.phase=(tempo_boundary_phase_t)phase},decoded;
        OK(tempo_wire_pack_bound(&m,&b,20,&f)); f=transmit(f); OK(tempo_wire_unpack_bound(f,&decoded));
        CHECK_I(decoded.phase,phase); CHECK_U64(decoded.tag.time,8000000); CHECK_U64(decoded.tag.microstep,UINT32_MAX);
        CHECK_U64(decoded.epoch,17); CHECK_U64(decoded.covered_sequence,7); CHECK_U64(decoded.known,1);
        tempo_wire_frame_t *bad=mutate(f,19,2,0); CHECK_I(tempo_wire_unpack_bound(bad,&decoded),TEMPO_ERR_IO); CHECK_U64(decoded.known,0);
        tempo_wire_frame_free(bad); tempo_wire_frame_free(f); f=NULL;
    }
    tempo_bound_t b={.epoch=17,.covered_sequence=7},decoded;
    OK(tempo_wire_pack_bound(&m,&b,20,&f)); f=transmit(f); OK(tempo_wire_unpack_bound(f,&decoded)); CHECK(!decoded.known); tempo_wire_frame_free(f); f=NULL;
    b.known=1; b.tag=tempo_tag(TEMPO_TIME_NEVER,0); b.phase=TEMPO_CLOSED_BOUNDARY;
    OK(tempo_wire_pack_bound(&m,&b,20,&f)); f=transmit(f); OK(tempo_wire_unpack_bound(f,&decoded));
    CHECK(decoded.known); CHECK_U64(decoded.tag.time,TEMPO_TIME_NEVER); tempo_wire_frame_free(f); f=NULL;
    b.epoch=18; CHECK_I(tempo_wire_pack_bound(&m,&b,20,&f),TEMPO_ERR_INVALID_ARG); b.epoch=17;
    b.covered_sequence=8; CHECK_I(tempo_wire_pack_bound(&m,&b,20,&f),TEMPO_ERR_INVALID_ARG);
    b.covered_sequence=m.covered_sequence=m.sequence;
    CHECK_I(tempo_wire_pack_bound(&m,&b,20,&f),TEMPO_ERR_INVALID_ARG);
    m=envelope(TEMPO_WIRE_CAPABILITIES);
    tempo_capabilities_v2_t caps={TEMPO_V2_INIT(tempo_capabilities_v2_t),.features=TEMPO_FEATURE_EVENT|TEMPO_FEATURE_REGISTERED_WORK|TEMPO_FEATURE_PERIODIC,
        .period=1000,.phase=200,.resolution=100,.fixed_step=500},actual;
    OK(tempo_wire_pack_capabilities(&m,&caps,40,&f)); f=transmit(f); OK(tempo_wire_unpack_capabilities(f,&actual));
    CHECK_U64(actual.features,caps.features); CHECK_U64(actual.period,1000); CHECK_U64(actual.phase,200); CHECK_U64(actual.resolution,100); CHECK_U64(actual.fixed_step,500);
    CHECK_U64(actual.abi_version,TEMPO_ABI_V2); CHECK_U64(actual.struct_size,sizeof(actual));
    tempo_wire_frame_t *bad=mutate(f,0,128,0); CHECK_I(tempo_wire_unpack_capabilities(bad,&actual),TEMPO_ERR_IO); CHECK_U64(actual.features,0);
    tempo_wire_frame_free(bad); tempo_wire_frame_free(f); f=NULL;
    caps.resolution=0; CHECK_I(tempo_wire_pack_capabilities(&m,&caps,40,&f),TEMPO_ERR_INVALID_ARG);
}
static tempo_message_t event_record(void)
{
    return (tempo_message_t){.instance=123,.cause=99,.epoch=17,.origin_sequence=4,.source=10,.destination=11,.source_port=12,.destination_port=13,
        .connection=14,.flags=TEMPO_MESSAGE_ROUTED,.production={300000,7},.receive={500000,0},
        .order={.tag={500000,0},.source=15,.destination=16,.emission=17,.port=13}};
}
static void compare_event(const tempo_message_t *a,const tempo_message_t *b)
{
    CHECK_U64(a->instance,b->instance); CHECK_U64(a->cause,b->cause); CHECK_U64(a->epoch,b->epoch);
    CHECK_U64(a->origin_sequence,b->origin_sequence); CHECK_U64(a->source,b->source); CHECK_U64(a->destination,b->destination);
    CHECK_U64(a->source_port,b->source_port); CHECK_U64(a->destination_port,b->destination_port); CHECK_U64(a->connection,b->connection); CHECK_U64(a->flags,b->flags);
    CHECK_I(tempo_tag_cmp(a->production,b->production),0); CHECK_I(tempo_tag_cmp(a->receive,b->receive),0);
    CHECK_I(tempo_semantic_key_compare(&a->order,&b->order),0); CHECK_I(a->value.type,b->value.type);
}
static void exact_events(void)
{
    tempo_wire_message_t m=envelope(TEMPO_WIRE_EVENT); uint8_t data[]={0,255,128,0,1};
    for (unsigned type=0;type<TEMPO_TYPE__COUNT;type++) {
        tempo_message_t e=event_record(),decoded; e.value.type=(tempo_type_t)type;
        switch (type) {
        case TEMPO_TYPE_BOOL: e.value.scalar.b=true; break;
        case TEMPO_TYPE_INT64: e.value.scalar.i64=INT64_MIN; break;
        case TEMPO_TYPE_FLOAT32: e.value.scalar.f32=-0.0f; break;
        case TEMPO_TYPE_FLOAT64: e.value.scalar.f64=-DBL_MAX; break;
        case TEMPO_TYPE_BYTES: e.value.bytes=data; e.value.size=sizeof(data); break;
        }
        tempo_wire_frame_t *f=NULL; OK(tempo_wire_pack_event(&m,&e,133,&f)); f=transmit(f); OK(tempo_wire_unpack_event(f,&decoded));
        compare_event(&e,&decoded); CHECK_U64(decoded.value.size,e.value.size);
        const uint8_t *encoded=tempo_wire_message(f)->payload;
        if (type==TEMPO_TYPE_BOOL) CHECK_U64(encoded[119],1);
        if (type==TEMPO_TYPE_INT64) { CHECK_U64(encoded[112],128); CHECK_U64(encoded[119],0); }
        if (type==TEMPO_TYPE_FLOAT32) { CHECK_U64(encoded[116],128); CHECK_U64(encoded[112],0); }
        if (type==TEMPO_TYPE_FLOAT64) { CHECK_U64(encoded[112],255); CHECK_U64(encoded[113],239); }

        if (type==TEMPO_TYPE_BYTES) CHECK(!memcmp(decoded.value.bytes,data,sizeof(data)));
        else if (type==TEMPO_TYPE_BOOL) CHECK(decoded.value.scalar.b);
        else if (type==TEMPO_TYPE_INT64) CHECK_I(decoded.value.scalar.i64,INT64_MIN);
        else if (type==TEMPO_TYPE_FLOAT32) { CHECK(decoded.value.scalar.f32==0); CHECK(signbit(decoded.value.scalar.f32)); }
        else CHECK(decoded.value.scalar.f64==-DBL_MAX);
        /* Byte-for-byte re-encoding retains model IDs independently of worker IDs. */
        tempo_wire_frame_t *copy=NULL; OK(tempo_wire_pack_event(&m,&decoded,133,&copy)); size_t size=0; const uint8_t *bytes=tempo_wire_bytes(f,&size);
        CHECK(!memcmp(bytes,tempo_wire_bytes(copy,NULL),size)); tempo_wire_frame_free(copy);
        tempo_wire_frame_t *bad=mutate(f,127,1,0); CHECK_I(tempo_wire_unpack_event(bad,&decoded),TEMPO_ERR_IO); CHECK_U64(decoded.instance,0); tempo_wire_frame_free(bad);
        bad=mutate(f,23,1,0); CHECK_I(tempo_wire_unpack_event(bad,&decoded),TEMPO_ERR_UNSUPPORTED); tempo_wire_frame_free(bad);
        bad=mutate(f,31,18,0); CHECK_I(tempo_wire_unpack_event(bad,&decoded),TEMPO_ERR_IO); tempo_wire_frame_free(bad);
        bad=mutate(f,123,250,0); CHECK_I(tempo_wire_unpack_event(bad,&decoded),TEMPO_ERR_IO); tempo_wire_frame_free(bad);
        if (type==TEMPO_TYPE_FLOAT64) {
            tempo_wire_frame_t *intermediate=mutate(f,112,127,0); bad=mutate(intermediate,113,255,0);
            CHECK_I(tempo_wire_unpack_event(bad,&decoded),TEMPO_ERR_IO); /* Nonfinite NaN bits. */
            tempo_wire_frame_free(bad); tempo_wire_frame_free(intermediate);
        }
        if (type==TEMPO_TYPE_BOOL) { bad=mutate(f,119,2,0); CHECK_I(tempo_wire_unpack_event(bad,&decoded),TEMPO_ERR_IO); tempo_wire_frame_free(bad); }
        if (type==TEMPO_TYPE_FLOAT32) { bad=mutate(f,112,1,0); CHECK_I(tempo_wire_unpack_event(bad,&decoded),TEMPO_ERR_IO); tempo_wire_frame_free(bad); }
        tempo_wire_frame_free(f);
    }
    tempo_message_t e=event_record(); e.value.type=TEMPO_TYPE_FLOAT64; e.value.scalar.f64=NAN; tempo_wire_frame_t *f=NULL;
    CHECK_I(tempo_wire_pack_event(&m,&e,128,&f),TEMPO_ERR_INVALID_ARG); e.value.scalar.f64=1;
    e.flags|=TEMPO_MESSAGE_PROVISIONAL; CHECK_I(tempo_wire_pack_event(&m,&e,128,&f),TEMPO_ERR_UNSUPPORTED); e.flags=TEMPO_MESSAGE_ROUTED;
    e.order.tag.time++; CHECK_I(tempo_wire_pack_event(&m,&e,128,&f),TEMPO_ERR_INVALID_ARG); e.order.tag=e.receive;
    CHECK_I(tempo_wire_pack_event(&m,&e,127,&f),TEMPO_ERR_OVERFLOW);
    e.value.type=TEMPO_TYPE_BYTES; e.value.bytes=data; e.value.size=5; CHECK_I(tempo_wire_pack_event(&m,&e,132,&f),TEMPO_ERR_OVERFLOW);
    e.value.bytes=NULL; CHECK_I(tempo_wire_pack_event(&m,&e,133,&f),TEMPO_ERR_INVALID_ARG);
}
static void provisional_events(void)
{
    tempo_message_t e=event_record(),decoded; e.trial=42; e.flags|=TEMPO_MESSAGE_PROVISIONAL;
    tempo_wire_message_t m=envelope(TEMPO_WIRE_EVENT); tempo_wire_frame_t *f=NULL;
    CHECK_I(tempo_wire_pack_event(&m,&e,4096,&f),TEMPO_ERR_UNSUPPORTED); CHECK(!f);
    m.type=TEMPO_WIRE_TW_EVENT; OK(tempo_wire_pack_event(&m,&e,4096,&f));
    f=transmit(f); OK(tempo_wire_unpack_event(f,&decoded)); compare_event(&e,&decoded); CHECK_U64(decoded.trial,42);
    tempo_wire_frame_free(f);
}
int main(void) { RUN(time_controls); RUN(bounds_and_capabilities); RUN(exact_events); RUN(provisional_events); return TEST_RESULT(); }
