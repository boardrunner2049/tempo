#include "tempo/tempo.h"
#include "tempo_test.h"

typedef struct {
    const tempo_participant_context_t *ctx;
    tempo_time_t time, delivered;
    unsigned source, emitted, deliveries;
    tempo_time_t prediction;
    double integral;
} fixture;

static int initialize(void *self, const tempo_participant_context_t *ctx)
{
    ((fixture *)self)->ctx = ctx;
    return TEMPO_OK;
}
static int advance(void *self, tempo_time_t target, tempo_advance_result_t *out)
{
    fixture *p = self;
    if (p->source && !p->emitted && target >= 300000) {
        p->time = 300000;
        p->emitted = 1;
        p->ctx->outputs[0].scalar.f64 = 1;
        out->reason = TEMPO_EVENT;
    } else {
        if (!p->source)
            p->integral += (double)(target - p->time) * p->ctx->inputs[0].scalar.f64;
        p->time = target;
        out->reason = TEMPO_TARGET_REACHED;
    }
    out->reached_time = p->time;
    return TEMPO_OK;
}
static int inputs(void *self, const uint32_t *slots, uint32_t n)
{
    fixture *p = self;
    if (!p->source && p->ctx->inputs[0].scalar.f64 == 1) {
        p->delivered = p->time;
        p->deliveries++;
    }
    return TEMPO_OK;
}
static tempo_time_t next_activity(void *self)
{
    fixture *p = self;
    return p->source && !p->emitted ? p->prediction : TEMPO_TIME_NEVER;
}
static void destroy(void *self) { (void)self; }
static const tempo_participant_vtable_t vt = {
    .type_name = "causality", .initialize = initialize,
    .advance_to = advance, .inputs_changed = inputs, .destroy = destroy,
    .next_event_time = next_activity
};
static void run_case(tempo_time_t delay, unsigned reverse, unsigned cycle, unsigned promise)
{
    tempo_federation_spec_t *spec = tempo_spec_new();
    uint32_t src, dst;
    fixture source = {.source = 1, .prediction = promise == 3 ? 300000 : 1000000};
    fixture destination = {0};
    tempo_capabilities_t caps = {.flags = TEMPO_CAP_EARLY_RETURN | TEMPO_CAP_SAME_TIME_ITER};
    if (promise == 1) caps.flags |= TEMPO_CAP_PREDICT_NEXT;
    if (promise >= 2) caps.flags |= TEMPO_CAP_AUTONOMOUS_BOUND;
    CHECK_I(tempo_spec_set_quantum(spec, 1000000), TEMPO_OK);
    CHECK_I(tempo_spec_set_end_time(spec, 2000000), TEMPO_OK);
    if (reverse) {
        tempo_spec_add_participant(spec, "destination", "causality", &dst);
        tempo_spec_add_participant(spec, "source", "causality", &src);
    } else {
        tempo_spec_add_participant(spec, "source", "causality", &src);
        tempo_spec_add_participant(spec, "destination", "causality", &dst);
    }
    tempo_spec_add_port(spec, src, "out", TEMPO_PORT_OUTPUT, TEMPO_TYPE_FLOAT64, 0, NULL);
    tempo_spec_add_port(spec, dst, "in", TEMPO_PORT_INPUT, TEMPO_TYPE_FLOAT64, 0, NULL);
    tempo_spec_add_connection(spec, "source.out", "destination.in", delay, NULL);
    if (cycle) {
        tempo_spec_add_port(spec, dst, "out", TEMPO_PORT_OUTPUT, TEMPO_TYPE_FLOAT64, 0, NULL);
        tempo_spec_add_port(spec, src, "in", TEMPO_PORT_INPUT, TEMPO_TYPE_FLOAT64, 0, NULL);
        tempo_spec_add_connection(spec, "destination.out", "source.in", 0, NULL);
    }
    tempo_plan_t *plan = tempo_compile(spec, NULL);
    CHECK(plan != NULL);
    if (plan) {
        tempo_scheduler_t *s = tempo_scheduler_new(plan);
        CHECK_I(tempo_scheduler_bind(s, src, &vt, &source, &caps), TEMPO_OK);
        CHECK_I(tempo_scheduler_bind(s, dst, &vt, &destination, &caps), TEMPO_OK);
        CHECK_I(tempo_scheduler_init(s), TEMPO_OK);
        int rc = tempo_scheduler_run(s);
        if (promise == 2) {
            CHECK_I(rc, TEMPO_ERR_PARTICIPANT);
            CHECK(strstr(tempo_scheduler_error(s), "violates production bound") != NULL);
        } else if (cycle) {
            CHECK(rc < 0);
            CHECK(strstr(tempo_scheduler_error(s), "progress") != NULL);
            CHECK_U64(source.time,0);CHECK_U64(destination.time,0);
        } else {
            CHECK_I(rc, TEMPO_OK);
            CHECK_U64(destination.deliveries, 1);
            CHECK_U64(destination.delivered, 300000 + delay);
            CHECK_F(destination.integral, 2000000 - 300000 - delay, 0.5);
        }
        tempo_scheduler_free(s);
        tempo_plan_free(plan);
    }
    tempo_spec_free(spec);
}
int main(void)
{
    const tempo_time_t delays[] = {200000, 0, 1000000};
    for (unsigned reverse = 0; reverse < 2; reverse++) {
        for (unsigned promise = 0; promise < 4; promise++)
            for (unsigned i = 0; i < 3; i++) run_case(delays[i], reverse, 0, promise);
        run_case(0, reverse, 1, 0);
    }
    return TEST_RESULT();
}
