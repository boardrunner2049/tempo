#include "tempo/tempo.h"
#include "tempo_test.h"
#include <math.h>

typedef struct {
    const tempo_adapter_context_t *ctx;
    double initial, value, seen[32];
    tempo_tag_t ticks[32], events[32];
    tempo_sample_provenance_t provenance[32];
    unsigned n_ticks, n_events, initializations;
    double held_at_event;
    bool initial_effect, forward;
} model;
static void output(model *m)
{
    tempo_slot_t *slot = &m->ctx->outputs[0];
    switch (m->ctx->output_desc[0].type) {
    case TEMPO_TYPE_FLOAT64: slot->scalar.f64 = m->value; break;
    case TEMPO_TYPE_INT64: slot->scalar.i64 = (int64_t)m->value; break;
    case TEMPO_TYPE_BYTES: slot->len = 4; memset(slot->bytes, (unsigned char)m->value, 4); break;
    default: CHECK(false); break;
    }
}
static double input(model *m)
{
    const tempo_slot_t *slot = &m->ctx->inputs[0];
    switch (m->ctx->input_desc[0].type) {
    case TEMPO_TYPE_FLOAT64: return slot->scalar.f64;
    case TEMPO_TYPE_INT64: return (double)slot->scalar.i64;
    case TEMPO_TYPE_BYTES:
        CHECK_U64(slot->len, 4);
        for (unsigned i=1; i<4; i++) CHECK_I(slot->bytes[i], slot->bytes[0]);
        return slot->bytes[0];
    default: CHECK(false); return 0;
    }
}
static int initialize(void *self, const tempo_adapter_context_t *ctx, tempo_capabilities_v2_t *actual)
{
    model *m = self; m->ctx = ctx; m->value = m->initial; m->initializations++;
    output(m);
    if (m->initial_effect) {
        tempo_payload_t v = {.type=TEMPO_TYPE_FLOAT64, .scalar.f64=99};
        return tempo_emit(ctx, 1, ctx->start, &v);
    }
    return TEMPO_OK;
}
static int activate(void *self, tempo_tag_t tag)
{
    model *m = self;
    CHECK(m->n_ticks < 32);
    if (m->n_ticks >= 32) return TEMPO_ERR_OVERFLOW;
    m->ticks[m->n_ticks] = tag;
    m->seen[m->n_ticks] = input(m);
    m->provenance[m->n_ticks] = m->ctx->input_provenance[0];
    CHECK(m->provenance[m->n_ticks].valid);
    CHECK_U64(m->provenance[m->n_ticks].interval_start, tag.time);
    m->n_ticks++; m->value++; output(m);
    return TEMPO_OK;
}
static int event(void *self, const tempo_message_t *message)
{
    model *m = self;
    CHECK(m->n_events < 32);
    if (m->n_events >= 32) return TEMPO_ERR_OVERFLOW;
    m->events[m->n_events++] = message->receive;
    m->held_at_event = input(m);
    m->value = message->value.scalar.f64; output(m);
    if (m->forward) return tempo_emit(m->ctx, 1, message->receive, &message->value);
    return TEMPO_OK;
}
static int reset(void *self)
{
    model *m = self; m->n_ticks = m->n_events = 0;
    return initialize(m, m->ctx, NULL);
}
static const tempo_adapter_t adapter = { TEMPO_V2_INIT(tempo_adapter_t), .name="periodic-fixture",
    .capabilities = { TEMPO_V2_INIT(tempo_capabilities_v2_t), .resolution=1,
        .features=TEMPO_FEATURE_EVENT | TEMPO_FEATURE_REGISTERED_WORK | TEMPO_FEATURE_PERIODIC |
            TEMPO_FEATURE_CONSTANT_INPUT | TEMPO_FEATURE_RESET },
    .initialize=initialize, .activate=activate, .event=event, .reset=reset };
typedef struct { tempo_plan_t *plan; tempo_runtime_t *runtime; uint32_t a,b; } fixture;
static fixture setup(bool reverse, tempo_type_t type, tempo_time_t start, tempo_time_t end,
                     bool exact_routes, tempo_time_t event_delay, model *a, model *b, const tempo_adapter_t *b_adapter,
                     uint32_t trace_capacity)
{
    fixture f = {0}; tempo_federation_spec_t *s = tempo_spec_new();
    tempo_spec_set_policy(s, "periodic"); tempo_spec_set_end_time(s,end);
    CHECK_I(tempo_spec_add_participant(s, reverse ? "B" : "A", "periodic-fixture", reverse ? &f.b : &f.a), TEMPO_OK);
    CHECK_I(tempo_spec_add_participant(s, reverse ? "A" : "B", "periodic-fixture", reverse ? &f.a : &f.b), TEMPO_OK);
    for (uint32_t id=0; id<2; id++) {
        CHECK_I(tempo_spec_add_port(s,id,"sample",TEMPO_PORT_INPUT,type,type==TEMPO_TYPE_BYTES?16:0,NULL),TEMPO_OK);
        CHECK_I(tempo_spec_add_port(s,id,"event",TEMPO_PORT_INPUT,TEMPO_TYPE_FLOAT64,0,NULL),TEMPO_OK);
        CHECK_I(tempo_spec_add_port(s,id,"out",TEMPO_PORT_OUTPUT,type,type==TEMPO_TYPE_BYTES?16:0,NULL),TEMPO_OK);
        CHECK_I(tempo_spec_add_port(s,id,"pulse",TEMPO_PORT_OUTPUT,TEMPO_TYPE_FLOAT64,0,NULL),TEMPO_OK);
    }
    tempo_connection_config_t c = {TEMPO_V2_INIT(tempo_connection_config_t), .kind=TEMPO_COMM_SAMPLED,.sampling=TEMPO_SAMPLE_CONSTANT};
    CHECK_I(tempo_spec_connect(s,"A.out","B.sample",&c,NULL),TEMPO_OK);
    CHECK_I(tempo_spec_connect(s,"B.out","A.sample",&c,NULL),TEMPO_OK);
    if (exact_routes) {
        c.kind=TEMPO_COMM_EVENT; c.sampling=TEMPO_SAMPLE_NONE; c.delay=event_delay;
        CHECK_I(tempo_spec_connect(s,"A.pulse","B.event",&c,NULL),TEMPO_OK);
        CHECK_I(tempo_spec_connect(s,"B.pulse","A.event",&c,NULL),TEMPO_OK);
    }
    tempo_diagnostics_t diagnostic; f.plan=tempo_compile(s,&diagnostic); CHECK(f.plan);
    tempo_spec_free(s);
    tempo_runtime_config_t config={TEMPO_V2_INIT(tempo_runtime_config_t), .start=start,.end=end,.work_budget=1,
        .max_microsteps=100,.max_payload=1024,.max_pending=128,.diagnostic_capacity=trace_capacity};
    f.runtime=tempo_runtime_new(f.plan,&config); CHECK(f.runtime);
    CHECK_I(tempo_runtime_bind(f.runtime,f.a,&adapter,a),TEMPO_OK);
    CHECK_I(tempo_runtime_bind(f.runtime,f.b,b_adapter ? b_adapter : &adapter,b),TEMPO_OK);
    return f;
}
static int start(fixture *f, tempo_time_t a_phase, tempo_time_t b_phase)
{
    tempo_activation_t activations[]={ {.participant=f->b,.period=4000000,.phase=b_phase},
        {.participant=f->a,.period=1000000,.phase=a_phase} };
    tempo_periodic_config_t c={TEMPO_V2_INIT(tempo_periodic_config_t),.activations=activations,.count=2,
        .sample_phase=TEMPO_SAMPLE_BEFORE_INSTANT};
    return tempo_runtime_start(f->runtime,tempo_periodic_policy(),&c);
}
static void cleanup(fixture *f) { tempo_runtime_free(f->runtime); tempo_plan_free(f->plan); }
static void multirate_table(void)
{
    tempo_semantic_key_t reference[10] = {0};
    const tempo_type_t types[]={TEMPO_TYPE_FLOAT64,TEMPO_TYPE_INT64,TEMPO_TYPE_BYTES};
    for (unsigned type=0; type<3; type++) for (unsigned reverse=0; reverse<2; reverse++) {
        model a={.initial=10},b={.initial=20};
        fixture f=setup(reverse,types[type],0,8000000,false,0,&a,&b,NULL,reverse?0:100);
        CHECK_I(start(&f,0,0),TEMPO_OK);
        CHECK_U64(a.initializations,1); CHECK_U64(a.n_ticks,0); CHECK_U64(b.n_ticks,0);
        for (unsigned run=0; run<2; run++) {
            CHECK_I(tempo_runtime_run(f.runtime),TEMPO_COMPLETE);
            CHECK_U64(a.n_ticks,8); CHECK_U64(b.n_ticks,2);
            for (unsigned i=0; i<8; i++) {
                CHECK_U64(a.ticks[i].time,i*1000000); CHECK_U64(a.ticks[i].microstep,0);
                CHECK_F(a.seen[i],i==0?20:i<=4?21:22,0);
                CHECK_U64(a.provenance[i].interval_end,(i+1)*1000000);
                CHECK(a.provenance[i].sample.time <= a.ticks[i].time);
            }
            CHECK_U64(b.ticks[0].time,0); CHECK_U64(b.ticks[1].time,4000000);
            CHECK_F(b.seen[0],10,0); CHECK_F(b.seen[1],14,0);
            CHECK_U64(b.provenance[1].sample.time,3000000);
            CHECK_U64(b.provenance[1].interval_end,8000000);
            tempo_runtime_stats_t stats=tempo_runtime_statistics(f.runtime);
            CHECK_U64(stats.activations,10); CHECK_U64(stats.events,0); CHECK_U64(stats.committed,10);
            CHECK_U64(stats.pending_peak,2); CHECK_U64(stats.checkpoints,0);
            CHECK_U64(tempo_runtime_committed_count(f.runtime),10);
            for (size_t i=0;i<10;i++) {
                const tempo_message_t *m=tempo_runtime_committed_event(f.runtime,i);
                if (!type && !reverse && !run) reference[i]=m->order;
                else CHECK_I(tempo_semantic_key_compare(&reference[i],&m->order),0);
                CHECK(m->flags & TEMPO_MESSAGE_ACTIVATION); CHECK(m->receive.time<8000000);
                if (i) CHECK(tempo_semantic_key_compare(&tempo_runtime_committed_event(f.runtime,i-1)->order,&m->order)<0);
            }
            if (!run) CHECK_I(tempo_runtime_reset(f.runtime),TEMPO_OK);
        }
        cleanup(&f);
    }
}
static void phase_and_start(void)
{
    for (unsigned later=0;later<2;later++) {
        model a={.initial=10},b={.initial=20};
        fixture f=setup(false,TEMPO_TYPE_FLOAT64,later?2250000:0,8000000,false,0,&a,&b,NULL,0);
        CHECK_I(start(&f,500000,1000000),TEMPO_OK);
        CHECK_I(tempo_runtime_run(f.runtime),TEMPO_COMPLETE);
        CHECK_U64(a.n_ticks,later?6:8); CHECK_U64(b.n_ticks,later?1:2);
        CHECK_U64(a.ticks[0].time,later?2500000:500000); CHECK_U64(b.ticks[0].time,later?5000000:1000000);
        CHECK_U64(a.ticks[a.n_ticks-1].time,7500000);
        cleanup(&f);
    }
}
static void exact_events_between_ticks(void)
{
    for (unsigned reverse=0;reverse<2;reverse++) {
        model a={.initial=10},b={.initial=20,.forward=true};
        fixture f=setup(reverse,TEMPO_TYPE_FLOAT64,0,8000000,true,0,&a,&b,NULL,100);
        tempo_payload_t value={.type=TEMPO_TYPE_FLOAT64,.scalar.f64=99};
        CHECK_I(tempo_runtime_inject(f.runtime,f.b,1,tempo_tag(300000,0),&value),TEMPO_OK);
        CHECK_I(tempo_runtime_inject(f.runtime,f.b,1,tempo_tag(8000000,0),&value),TEMPO_OK);
        CHECK_I(start(&f,0,0),TEMPO_OK);
        CHECK_I(tempo_runtime_run(f.runtime),TEMPO_COMPLETE);
        CHECK_U64(a.n_ticks,8); CHECK_U64(b.n_ticks,2);
        CHECK_U64(a.n_events,1); CHECK_U64(b.n_events,1);
        CHECK_U64(b.events[0].time,300000); CHECK_U64(b.events[0].microstep,0);
        CHECK_U64(a.events[0].time,300000); CHECK_U64(a.events[0].microstep,1);
        CHECK_F(b.held_at_event,10,0); CHECK_F(a.held_at_event,20,0);
        CHECK_F(a.seen[1],99,0); CHECK_U64(a.provenance[1].sample.time,300000);
        CHECK_F(a.seen[4],99,0); CHECK_F(a.seen[5],100,0);
        CHECK(tempo_runtime_peek(f.runtime));
        if (tempo_runtime_peek(f.runtime)) CHECK_U64(tempo_runtime_peek(f.runtime)->receive.time,8000000);
        CHECK_U64(tempo_runtime_statistics(f.runtime).events,2);
        cleanup(&f);
    }
}
static void preinstant_sampling(void)
{
    for (unsigned reverse=0;reverse<2;reverse++) {
        model a={.initial=10,.initial_effect=true},b={.initial=20};
        fixture f=setup(reverse,TEMPO_TYPE_FLOAT64,0,8000000,true,4000000,&a,&b,NULL,100);
        CHECK_I(start(&f,0,0),TEMPO_OK); CHECK_I(tempo_runtime_run(f.runtime),TEMPO_COMPLETE);
        CHECK_U64(b.n_events,1); CHECK_U64(b.events[0].time,4000000);
        CHECK_F(a.seen[4],21,0); CHECK_F(a.seen[5],100,0);
        CHECK_F(b.seen[1],14,0); CHECK_F(b.value,100,0);
        bool event_seen=false;
        for (size_t i=0;i<tempo_runtime_committed_count(f.runtime);i++) {
            const tempo_message_t *m=tempo_runtime_committed_event(f.runtime,i);
            if (m->receive.time==4000000 && !(m->flags&TEMPO_MESSAGE_ACTIVATION)) event_seen=true;
            if (m->receive.time==4000000 && (m->flags&TEMPO_MESSAGE_ACTIVATION)) CHECK(event_seen);
        }
        cleanup(&f);
    }
}
static void invalid_profiles(void)
{
    for (unsigned mode=0;mode<5;mode++) {
        model a={.initial=10},b={.initial=20}; tempo_adapter_t modified=adapter;
        if (mode==0 || mode==4) { modified.capabilities.features &= ~TEMPO_FEATURE_EVENT; modified.event=NULL; }
        if (mode==1) modified.capabilities.period=2000000;
        if (mode==2) modified.capabilities.features &= ~TEMPO_FEATURE_CONSTANT_INPUT;
        fixture f=setup(false,TEMPO_TYPE_FLOAT64,0,8000000,mode==0,0,&a,&b,&modified,0);
        if (mode==3) {
            tempo_payload_t value={.type=TEMPO_TYPE_FLOAT64,.scalar.f64=99};
            CHECK_I(tempo_runtime_inject(f.runtime,f.b,0,tempo_tag(300000,0),&value),TEMPO_OK);
        }
        int rc=start(&f,0,0);
        if (mode==4) { CHECK_I(rc,TEMPO_OK); CHECK_I(tempo_runtime_run(f.runtime),TEMPO_COMPLETE); CHECK_U64(b.n_ticks,2); }
        else {
            CHECK(rc<0); CHECK_U64(a.n_ticks,0); CHECK_U64(b.n_ticks,0);
            CHECK(strstr(tempo_runtime_error(f.runtime),mode==0?"EVENT":mode==1?"period/phase":mode==2?"constant-hold":"separate event port"));
        }
        cleanup(&f);
    }
}
static void near_infinity_and_empty_schedule(void)
{
    for (unsigned mode=0;mode<2;mode++) {
        model a={.initial=10},b={.initial=20};
        tempo_time_t beginning = mode ? 0 : TEMPO_TIME_NEVER-5;
        tempo_time_t end = mode ? 1 : TEMPO_TIME_NEVER-1;
        fixture f=setup(false,TEMPO_TYPE_FLOAT64,beginning,end,false,0,&a,&b,NULL,0);
        tempo_activation_t activations[]={ {.participant=f.a,.period=mode?10:1,.phase=mode?5:0},
            {.participant=f.b,.period=mode?10:TEMPO_TIME_NEVER-1,.phase=mode?5:TEMPO_TIME_NEVER-2} };
        tempo_periodic_config_t c={TEMPO_V2_INIT(tempo_periodic_config_t),.activations=activations,.count=2,
            .sample_phase=TEMPO_SAMPLE_BEFORE_INSTANT};
        CHECK_I(tempo_runtime_start(f.runtime,tempo_periodic_policy(),&c),TEMPO_OK);
        tempo_payload_t value; CHECK_I(tempo_runtime_value(f.runtime,f.b,TEMPO_PORT_INPUT,0,&value),TEMPO_OK);
        CHECK_F(value.scalar.f64,10,0); /* Initial hold exists even without ticks. */
        CHECK_I(tempo_runtime_run(f.runtime),TEMPO_COMPLETE);
        CHECK_U64(a.n_ticks,mode?0:4); CHECK_U64(b.n_ticks,mode?0:1);
        if (!mode) CHECK_U64(b.ticks[0].time,TEMPO_TIME_NEVER-2);
        CHECK(tempo_runtime_peek(f.runtime)==NULL);
        cleanup(&f);
    }
}
static int portless_activate(void *self, tempo_tag_t tag)
{
    model *m=self;
    if (m->n_ticks>=32) return TEMPO_ERR_OVERFLOW;
    m->ticks[m->n_ticks++]=tag;
    return TEMPO_OK;
}
static void portless_periodic_participant(void)
{
    tempo_federation_spec_t *s=tempo_spec_new(); uint32_t id;
    tempo_spec_set_policy(s,"periodic"); tempo_spec_set_end_time(s,4);
    CHECK_I(tempo_spec_add_participant(s,"clock","portless",&id),TEMPO_OK);
    tempo_plan_t *p=tempo_compile(s,NULL); CHECK(p); tempo_spec_free(s);
    tempo_runtime_config_t config={TEMPO_V2_INIT(tempo_runtime_config_t),.end=4,
        .work_budget=1,.max_microsteps=10,.max_payload=16,.max_pending=1};
    tempo_runtime_t *r=tempo_runtime_new(p,&config); CHECK(r);
    tempo_adapter_t ticks={TEMPO_V2_INIT(tempo_adapter_t),.name="portless",
        .capabilities={TEMPO_V2_INIT(tempo_capabilities_v2_t),.resolution=1,
            .features=TEMPO_FEATURE_PERIODIC|TEMPO_FEATURE_REGISTERED_WORK},.activate=portless_activate};
    model m={0}; CHECK_I(tempo_runtime_bind(r,id,&ticks,&m),TEMPO_OK);
    tempo_activation_t activation={.participant=id,.period=1};
    tempo_periodic_config_t periodic={TEMPO_V2_INIT(tempo_periodic_config_t),.activations=&activation,.count=1,
        .sample_phase=TEMPO_SAMPLE_BEFORE_INSTANT};
    CHECK_I(tempo_runtime_start(r,tempo_periodic_policy(),&periodic),TEMPO_OK);
    CHECK_I(tempo_runtime_run(r),TEMPO_COMPLETE); CHECK_U64(m.n_ticks,4);
    for (unsigned i=0;i<4;i++) CHECK_U64(m.ticks[i].time,i);
    CHECK_U64(tempo_runtime_statistics(r).pending_peak,1);
    CHECK_U64(tempo_runtime_statistics(r).state_bytes,0);
    tempo_runtime_free(r); tempo_plan_free(p);
}
static void checked_activation_arithmetic(void)
{
    tempo_time_t result=0;
    CHECK_I(tempo_activation_time(1000000,500000,7,&result),TEMPO_OK); CHECK_U64(result,7500000);
    CHECK_I(tempo_activation_time(0,0,0,&result),TEMPO_ERR_INVALID_ARG);
    CHECK_I(tempo_activation_time(1,1,0,&result),TEMPO_ERR_INVALID_ARG);
    CHECK_I(tempo_activation_time(TEMPO_TIME_NEVER,0,0,&result),TEMPO_ERR_INVALID_ARG);
    CHECK_I(tempo_activation_time(2,0,UINT64_MAX,&result),TEMPO_ERR_OVERFLOW);
    CHECK_I(tempo_activation_time(1,0,TEMPO_TIME_NEVER-1,&result),TEMPO_OK); CHECK_U64(result,TEMPO_TIME_NEVER-1);
    CHECK_I(tempo_activation_time(1,0,TEMPO_TIME_NEVER,&result),TEMPO_ERR_OVERFLOW);
}
int main(void)
{
    RUN(multirate_table); RUN(phase_and_start); RUN(exact_events_between_ticks);
    RUN(preinstant_sampling); RUN(invalid_profiles); RUN(near_infinity_and_empty_schedule); RUN(portless_periodic_participant); RUN(checked_activation_arithmetic);
    return TEST_RESULT();
}
