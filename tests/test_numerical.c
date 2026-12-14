#include "tempo/tempo.h"
#include "tempo_test.h"
#include <math.h>

typedef struct {
    const tempo_adapter_context_t *ctx;
    double initial, state, gain, offset;
    tempo_time_t time;
    unsigned transitions, saves, releases, evaluations;
    bool timer, fail, emit_evaluation, fail_reset;
    tempo_sample_provenance_t observed;
} integrator;
typedef struct { double state; tempo_time_t time; unsigned transitions; } snapshot;
static int initialize(void *self, const tempo_adapter_context_t *ctx, tempo_capabilities_v2_t *actual)
{
    integrator *m = self; m->ctx = ctx; m->state = m->initial; m->time = ctx->start.time;
    ctx->outputs[0].scalar.f64 = m->state;
    return TEMPO_OK;
}
static int advance(void *self, const tempo_time_grant_t *grant, tempo_step_result_t *out)
{
    integrator *m = self;
    CHECK(grant->provisional);
    CHECK(grant->allowed.time > m->time);
    m->observed = m->ctx->input_provenance[0];
    CHECK(m->observed.valid);
    CHECK_U64(m->observed.interval_start, m->time);
    CHECK_U64(m->observed.interval_end, grant->allowed.time);
    m->state += (double)(grant->allowed.time - m->time) * 1e-9 * m->ctx->inputs[0].scalar.f64;
    m->time = grant->allowed.time; m->transitions++;
    m->ctx->outputs[0].scalar.f64 = m->state;
    *out = (tempo_step_result_t){ .request_id = grant->request_id, .reached = grant->allowed,
        .phase = TEMPO_PRE_EVENT, .reason = TEMPO_TARGET_REACHED };
    if (m->timer) {
        tempo_payload_t value = { .type = TEMPO_TYPE_FLOAT64, .scalar.f64 = m->state };
        int rc = tempo_schedule(m->ctx, 0, tempo_tag(1000000000, 0), &value);
        if (rc < 0) return rc;
    }
    return m->fail ? TEMPO_ERR_PARTICIPANT : TEMPO_OK;
}
static int evaluate(void *self)
{
    integrator *m = self; m->evaluations++;
    m->ctx->outputs[0].scalar.f64 = m->offset + m->gain * m->ctx->inputs[0].scalar.f64;
    if (m->emit_evaluation) {
        tempo_payload_t value = {.type = TEMPO_TYPE_FLOAT64};
        return tempo_schedule(m->ctx, 0, tempo_tag(1, 0), &value);
    }
    return TEMPO_OK;
}
static int save(void *self, void **token, size_t *bytes)
{
    integrator *m = self; snapshot *s = malloc(sizeof(*s));
    if (!s) return TEMPO_ERR_NO_MEMORY;
    *s = (snapshot){ m->state, m->time, m->transitions };
    *token = s; *bytes = sizeof(*s); m->saves++;
    return TEMPO_OK;
}
static int restore(void *self, const void *token)
{
    integrator *m = self; const snapshot *s = token;
    m->state = s->state; m->time = s->time; m->transitions = s->transitions;
    return TEMPO_OK;
}
static void release(void *self, void *token) { ((integrator *)self)->releases++; free(token); }
static int reset(void *self)
{
    integrator *m = self; m->transitions = 0;
    if (m->fail_reset) return TEMPO_ERR_PARTICIPANT;
    return initialize(m, m->ctx, NULL);
}
static const tempo_adapter_t adapter = { TEMPO_V2_INIT(tempo_adapter_t), .name = "integrator",
    .capabilities = { TEMPO_V2_INIT(tempo_capabilities_v2_t), .resolution = 1,
        .features = TEMPO_FEATURE_VARIABLE_STEP | TEMPO_FEATURE_PRE_EVENT | TEMPO_FEATURE_CONSTANT_INPUT |
            TEMPO_FEATURE_RESTORE_COMPLETE | TEMPO_FEATURE_STAGED_EFFECTS | TEMPO_FEATURE_RESET | TEMPO_FEATURE_EVALUATE },
    .initialize = initialize, .advance = advance, .evaluate = evaluate, .save_state = save,
    .restore_state = restore, .release_state = release, .reset = reset };
static tempo_plan_t *plan(tempo_time_t end, tempo_time_t delay)
{
    tempo_federation_spec_t *s = tempo_spec_new();
    tempo_spec_set_policy(s, "numerical"); tempo_spec_set_end_time(s, end);
    uint32_t a,b;
    CHECK_I(tempo_spec_add_participant(s, "A", "integrator", &a), TEMPO_OK);
    CHECK_I(tempo_spec_add_participant(s, "B", "integrator", &b), TEMPO_OK);
    for (uint32_t i = 0; i < 2; i++) {
        CHECK_I(tempo_spec_add_port(s, i, "in", TEMPO_PORT_INPUT, TEMPO_TYPE_FLOAT64, 0, NULL), TEMPO_OK);
        CHECK_I(tempo_spec_add_port(s, i, "out", TEMPO_PORT_OUTPUT, TEMPO_TYPE_FLOAT64, 0, NULL), TEMPO_OK);
    }
    tempo_connection_config_t c = { TEMPO_V2_INIT(tempo_connection_config_t),
        .kind = TEMPO_COMM_SAMPLED, .sampling = TEMPO_SAMPLE_CONSTANT, .delay = delay };
    CHECK_I(tempo_spec_connect(s, "A.out", "B.in", &c, NULL), TEMPO_OK);
    CHECK_I(tempo_spec_connect(s, "B.out", "A.in", &c, NULL), TEMPO_OK);
    tempo_diagnostics_t diag;
    tempo_plan_t *p = tempo_compile(s, &diag);
    if (!p) fprintf(stderr, "compile: %s\n", diag.message);
    CHECK(p); tempo_spec_free(s); return p;
}
static tempo_runtime_t *runtime(tempo_plan_t *p, integrator models[2], uint32_t budget)
{
    tempo_runtime_config_t cfg = { TEMPO_V2_INIT(tempo_runtime_config_t),
        .end = tempo_plan_end_time(p), .work_budget = budget, .max_microsteps = 100,
        .max_payload = 1024, .max_pending = 1000, .diagnostic_capacity = 1000 };
    tempo_runtime_t *r = tempo_runtime_new(p, &cfg); CHECK(r);
    for (uint32_t i = 0; i < 2; i++) CHECK_I(tempo_runtime_bind(r, i, &adapter, &models[i]), TEMPO_OK);
    return r;
}
static tempo_numerical_config_t configuration(tempo_coupling_t coupling, bool iterative, uint32_t order[2])
{
    return (tempo_numerical_config_t){ TEMPO_V2_INIT(tempo_numerical_config_t), .coupling = coupling,
        .iterative = iterative, .max_iterations = 100, .step = 500000000,
        .absolute_tolerance = 1e-11, .relative_tolerance = 1e-11, .order = order, .order_count = 2 };
}
static void arithmetic_tables(void)
{
    for (unsigned iterative = 0; iterative < 2; iterative++)
    for (unsigned method = 0; method < 2; method++)
    for (unsigned reverse = 0; reverse < 2; reverse++) {
        uint32_t order[] = {reverse, 1-reverse};
        integrator models[] = {{.initial=1}, {.initial=2}};
        tempo_plan_t *p = plan(500000000, 0);
        tempo_runtime_t *r = runtime(p, models, 1);
        tempo_numerical_config_t c = configuration(method, iterative, order);
        CHECK_I(tempo_runtime_start(r, tempo_numerical_policy(), &c), TEMPO_OK);
        CHECK_I(tempo_runtime_progress(r), TEMPO_PROGRESSED);
        tempo_progress_state_t clocks;
        CHECK_I(tempo_runtime_clocks(r, order[0], &clocks), TEMPO_OK);
        CHECK_U64(clocks.committed.time, 0);
        CHECK_U64(clocks.speculative.time, 500000000);
        CHECK_I(tempo_runtime_run(r), TEMPO_COMPLETE);
        double a = iterative ? 8.0/3 : method && reverse ? 2.25 : 2;
        double b = iterative ? 10.0/3 : method && !reverse ? 3 : 2.5;
        CHECK_F(models[0].state, a, 1e-9); CHECK_F(models[1].state, b, 1e-9);
        CHECK_U64(models[0].transitions, 1); CHECK_U64(models[1].transitions, 1);
        CHECK_U64(models[0].time, 500000000); CHECK_U64(models[1].time, 500000000);
        CHECK_U64(tempo_runtime_statistics(r).state_bytes, 0);
        CHECK_U64(tempo_runtime_statistics(r).accepted_steps, 1);
        if (!iterative) {
            CHECK_U64(models[order[0]].observed.sample.time, 0);
            CHECK_U64(models[order[1]].observed.sample.time, method ? 500000000 : 0);
        }
        CHECK_I(tempo_runtime_reset(r), TEMPO_OK);
        CHECK_I(tempo_runtime_run(r), TEMPO_COMPLETE);
        CHECK_F(models[0].state, a, 1e-9); CHECK_F(models[1].state, b, 1e-9);
        tempo_runtime_free(r);
        CHECK_U64(models[0].saves, models[0].releases); CHECK_U64(models[1].saves, models[1].releases);
        tempo_plan_free(p);
    }
}
static void algebraic_loop(void)
{
    for (unsigned method = 0; method < 2; method++) {
        uint32_t order[] = {0,1};
        integrator models[] = {{.gain=.5,.offset=1}, {.gain=.25}};
        tempo_plan_t *p = plan(1, 0); tempo_runtime_t *r = runtime(p, models, 1);
        tempo_numerical_config_t c = configuration(method, true, order); c.algebraic = 1;
        CHECK_I(tempo_runtime_start(r, tempo_numerical_policy(), &c), TEMPO_OK);
        CHECK_I(tempo_runtime_run(r), TEMPO_COMPLETE);
        tempo_payload_t a,b;
        tempo_runtime_value(r, 0, TEMPO_PORT_OUTPUT, 0, &a);
        tempo_runtime_value(r, 1, TEMPO_PORT_OUTPUT, 0, &b);
        CHECK_F(a.scalar.f64, 8.0/7, 1e-9); CHECK_F(b.scalar.f64, 2.0/7, 1e-9);
        CHECK_U64(models[0].time, 0); CHECK_U64(models[1].time, 0);
        CHECK_U64(models[0].transitions, 0); CHECK_U64(models[1].transitions, 0);
        CHECK(models[0].evaluations > 1);
        tempo_runtime_free(r); tempo_plan_free(p);
    }
}
static void private_effects_and_failure(void)
{
    for (unsigned failure = 0; failure < 3; failure++) {
        uint32_t order[] = {0,1};
        integrator models[] = {{.initial=1,.timer=true}, {.initial=2,.fail=failure==2}};
        tempo_plan_t *p = plan(500000000, 0); tempo_runtime_t *r = runtime(p, models, 1);
        tempo_numerical_config_t c = configuration(TEMPO_JACOBI, true, order);
        if (failure == 1) c.max_iterations = 2;
        CHECK_I(tempo_runtime_start(r, tempo_numerical_policy(), &c), TEMPO_OK);
        CHECK_I(tempo_runtime_progress(r), TEMPO_PROGRESSED);
        CHECK(tempo_runtime_peek(r) == NULL); /* Candidate timer is private. */
        int rc = tempo_runtime_run(r);
        if (!failure) {
            CHECK_I(rc, TEMPO_COMPLETE);
            const tempo_message_t *m = tempo_runtime_peek(r); CHECK(m);
            if (m) { CHECK_F(m->value.scalar.f64, 8.0/3, 1e-9); CHECK(!(m->flags & TEMPO_MESSAGE_PROVISIONAL)); CHECK_U64(m->order.emission, 0); CHECK(m->instance > 1); }
            CHECK_U64(tempo_runtime_statistics(r).pending_peak, 1);
        } else {
            CHECK(rc < 0); CHECK(tempo_runtime_peek(r) == NULL);
            if (failure == 1) CHECK(strstr(tempo_runtime_error(r), "nonconvergence"));
            CHECK_F(models[0].state, 1, 0); CHECK_F(models[1].state, 2, 0);
            CHECK_U64(models[0].time, 0); CHECK_U64(models[1].time, 0);
            CHECK_U64(tempo_runtime_statistics(r).accepted_steps, 0);
        }
        CHECK_U64(tempo_runtime_statistics(r).state_bytes, 0);
        tempo_runtime_free(r); tempo_plan_free(p);
    }
}
static void invalid_profiles_and_cleanup(void)
{
    uint32_t order[] = {0,1};
    for (unsigned mode = 0; mode < 5; mode++) {
        integrator models[] = {{.initial=1,.emit_evaluation=mode==1,.fail_reset=mode==4}, {.initial=2}};
        tempo_plan_t *p = plan(500000000, mode==0 ? 1 : 0);
        tempo_runtime_t *r = runtime(p, models, 1);
        tempo_numerical_config_t c = configuration(TEMPO_JACOBI, true, order);
        if (mode == 1) c.algebraic = 1;
        int rc = tempo_runtime_start(r, tempo_numerical_policy(), &c);
        if (mode == 0) { CHECK_I(rc, TEMPO_ERR_UNSUPPORTED); CHECK(strstr(tempo_runtime_error(r), "history resolver")); }
        else {
            CHECK_I(rc, TEMPO_OK);
            rc = tempo_runtime_progress(r);
            if (mode == 1) { CHECK(rc < 0); CHECK(strstr(tempo_runtime_error(r), "cannot emit")); }
            else {
                CHECK_I(rc, TEMPO_PROGRESSED);
                CHECK(tempo_runtime_statistics(r).state_bytes > 0);
                if (mode == 4) CHECK_I(tempo_runtime_reset(r), TEMPO_ERR_PARTICIPANT);
                if (mode == 2) {
                    CHECK_I(tempo_runtime_reset(r), TEMPO_OK);
                    CHECK_U64(tempo_runtime_statistics(r).state_bytes, 0);
                    CHECK_F(models[0].state, 1, 0);
                    CHECK_I(tempo_runtime_run(r), TEMPO_COMPLETE);
                }
            }
        }
        tempo_runtime_free(r);
        CHECK_U64(models[0].saves, models[0].releases); CHECK_U64(models[1].saves, models[1].releases);
        tempo_plan_free(p);
    }
}
static void divergent_iteration(void)
{
    uint32_t order[] = {0,1};
    integrator models[] = {{.gain=2,.offset=1},{.gain=2,.offset=1}};
    tempo_plan_t *p = plan(1, 0); tempo_runtime_t *r = runtime(p, models, 1);
    tempo_numerical_config_t c = configuration(TEMPO_JACOBI, true, order);
    c.algebraic = 1; c.max_iterations = 8;
    CHECK_I(tempo_runtime_start(r, tempo_numerical_policy(), &c), TEMPO_OK);
    CHECK_I(tempo_runtime_run(r), TEMPO_ERR_NON_CONVERGENT);
    CHECK(strstr(tempo_runtime_error(r), "worst output"));
    tempo_payload_t value;
    tempo_runtime_value(r, 0, TEMPO_PORT_OUTPUT, 0, &value);
    CHECK_F(value.scalar.f64, 0, 0);
    CHECK_U64(tempo_runtime_statistics(r).accepted_steps, 0);
    CHECK_U64(tempo_runtime_statistics(r).iterations, 8);
    CHECK_U64(tempo_runtime_statistics(r).state_bytes, 0);
    tempo_runtime_free(r); tempo_plan_free(p);
}
static void accuracy_refinement(void)
{
    for (unsigned iterative=0; iterative<2; iterative++) for (unsigned method=0; method<2; method++) {
        double previous = INFINITY;
        for (unsigned steps=4; steps<=16; steps*=2) {
            uint32_t order[] = {0,1}; integrator models[] = {{.initial=1},{.initial=2}};
            tempo_plan_t *p = plan(1000000000, 0); tempo_runtime_t *r = runtime(p, models, 4);
            tempo_numerical_config_t c = configuration(method, iterative, order); c.step = 1000000000/steps;
            CHECK_I(tempo_runtime_start(r, tempo_numerical_policy(), &c), TEMPO_OK);
            CHECK_I(tempo_runtime_run(r), TEMPO_COMPLETE);
            double error = fmax(fabs(models[0].state-(cosh(1)+2*sinh(1))), fabs(models[1].state-(sinh(1)+2*cosh(1))));
            CHECK(error < previous); previous = error;
            printf("method=%u iterative=%u steps=%u endpoint_error=%.12g\n", method, iterative, steps, error);
            tempo_runtime_free(r); tempo_plan_free(p);
        }
    }
}
int main(void)
{
    RUN(arithmetic_tables); RUN(algebraic_loop); RUN(private_effects_and_failure);
    RUN(invalid_profiles_and_cleanup); RUN(divergent_iteration); RUN(accuracy_refinement);
    return TEST_RESULT();
}
