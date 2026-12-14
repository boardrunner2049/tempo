#include "tempo/tempo.h"
#include "tempo_test.h"
#include <math.h>

typedef struct {
    const tempo_adapter_context_t *ctx;
    double initial, state, gain, offset, rate;
    tempo_time_t time;
    unsigned transitions, saves, releases, evaluations, fail_save_number;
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
    m->state += (double)(grant->allowed.time - m->time) * 1e-9 * (m->rate ? m->rate : 1) * m->ctx->inputs[0].scalar.f64;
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
    integrator *m = self;
    if (m->fail_save_number && m->saves + 1 == m->fail_save_number) return TEMPO_ERR_PARTICIPANT;
    snapshot *s = malloc(sizeof(*s));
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
static tempo_numerical_config_t adaptive_configuration(uint32_t order[2], double tolerance)
{
    tempo_numerical_config_t c = configuration(TEMPO_JACOBI, false, order);
    c.step_control = TEMPO_STEP_DOUBLING; c.min_step = 125000000; c.max_step = 500000000;
    c.max_retries = 8; c.error_absolute_tolerance = tolerance;
    return c;
}
static int first_accepted(tempo_runtime_t *r)
{
    int rc = TEMPO_PROGRESSED;
    for (unsigned i = 0; i < 10000 && rc == TEMPO_PROGRESSED; i++) {
        uint64_t before = tempo_runtime_statistics(r).advances;
        rc = tempo_runtime_progress(r);
        CHECK(tempo_runtime_statistics(r).advances - before <= 1); /* budget=1 */
        if (tempo_runtime_statistics(r).accepted_steps) return rc;
        tempo_progress_state_t clock;
        tempo_runtime_clocks(r, 0, &clock); CHECK_U64(clock.committed.time, 0);
        tempo_runtime_clocks(r, 1, &clock); CHECK_U64(clock.committed.time, 0);
    }
    CHECK(rc != TEMPO_PROGRESSED);
    return rc;
}
static void adaptive_exact_table(void)
{
    for (unsigned reject = 0; reject < 2; reject++) {
        uint32_t order[] = {0,1}; integrator models[] = {{.initial=1},{.initial=2}};
        tempo_plan_t *p = plan(500000000, 0); tempo_runtime_t *r = runtime(p, models, 1);
        tempo_numerical_config_t c = adaptive_configuration(order, reject ? .1 : .13);
        CHECK_I(tempo_runtime_start(r, tempo_numerical_policy(), &c), TEMPO_OK);
        for (unsigned repetition = 0; repetition < 2; repetition++) {
            int rc = first_accepted(r);
            CHECK_I(rc, reject ? TEMPO_PROGRESSED : TEMPO_COMPLETE);
            CHECK_F(models[0].state, reject ? 1.515625 : 2.0625, 1e-12);
            CHECK_F(models[1].state, reject ? 2.28125 : 2.625, 1e-12);
            CHECK_U64(models[0].time, reject ? 250000000 : 500000000);
            CHECK_U64(models[1].time, models[0].time);
            CHECK_U64(models[0].transitions, 2); CHECK_U64(models[1].transitions, 2);
            tempo_runtime_stats_t stats = tempo_runtime_statistics(r);
            CHECK_U64(stats.error_estimates, reject ? 2 : 1);
            CHECK_U64(stats.error_rejections, reject ? 1 : 0);
            CHECK_U64(stats.accepted_steps, 1); CHECK_U64(stats.state_bytes, 0);
            tempo_progress_state_t clock; tempo_runtime_clocks(r, 0, &clock);
            CHECK_U64(clock.committed.time, models[0].time);
            CHECK_I(tempo_runtime_run(r), TEMPO_COMPLETE);
            if (!repetition) CHECK_I(tempo_runtime_reset(r), TEMPO_OK);
        }
        tempo_runtime_free(r);
        CHECK_U64(models[0].saves, models[0].releases); CHECK_U64(models[1].saves, models[1].releases);
        tempo_plan_free(p);
    }
}
static void adaptive_all_couplings(void)
{
    for (unsigned method=0; method<2; method++) for (unsigned iterative=0; iterative<2; iterative++)
    for (unsigned reverse=0; reverse<2; reverse++) {
        double reference[2] = {0}; uint32_t order[] = {reverse,1-reverse};
        for (unsigned adaptive=0; adaptive<2; adaptive++) {
            integrator models[] = {{.initial=1},{.initial=2}};
            tempo_plan_t *p = plan(500000000, 0); tempo_runtime_t *r = runtime(p, models, 1);
            tempo_numerical_config_t c = adaptive ? adaptive_configuration(order, 1) : configuration(method, iterative, order);
            c.coupling = method; c.iterative = iterative;
            if (!adaptive) c.step = 250000000;
            CHECK_I(tempo_runtime_start(r, tempo_numerical_policy(), &c), TEMPO_OK);
            CHECK_I(tempo_runtime_run(r), TEMPO_COMPLETE);
            if (!adaptive) { reference[0] = models[0].state; reference[1] = models[1].state; }
            else {
                CHECK_F(models[0].state, reference[0], 1e-10); CHECK_F(models[1].state, reference[1], 1e-10);
                CHECK_U64(models[0].transitions, 2); CHECK_U64(models[1].transitions, 2);
                CHECK_U64(tempo_runtime_statistics(r).accepted_steps, 1);
                CHECK_U64(tempo_runtime_statistics(r).provisional_accepts, 3);
            }
            tempo_runtime_free(r); tempo_plan_free(p);
        }
    }
}
static void adaptive_limits_and_reset(void)
{
    uint32_t order[] = {0,1};
    for (unsigned mode=0; mode<5; mode++) {
        integrator models[] = {{.initial=1},{.initial=2}};
        tempo_plan_t *p = plan(mode==2 || mode==3 ? 2 : 500000000, 0);
        tempo_runtime_t *r = runtime(p, models, 1);
        tempo_numerical_config_t c = adaptive_configuration(order, .1);
        if (mode==0) c.min_step = 500000000;
        if (mode==1) c.max_retries = 0;
        if (mode==2) { c.step = c.min_step = c.max_step = 2; models[0].rate = models[1].rate = 1e9; }
        if (mode==3) c.step = c.min_step = c.max_step = 1;
        if (mode==4) models[0].timer = true;
        int rc = tempo_runtime_start(r, tempo_numerical_policy(), &c);
        if (mode==3) { CHECK_I(rc, TEMPO_ERR_CONFIG); CHECK(strstr(tempo_runtime_error(r), "half-steps")); }
        else {
            CHECK_I(rc, TEMPO_OK);
            CHECK_I(tempo_runtime_run(r), mode==4 ? TEMPO_ERR_UNSUPPORTED : TEMPO_ERR_NON_CONVERGENT);
            CHECK(strstr(tempo_runtime_error(r), mode==4 ? "event-history" : mode==1 ? "retry limit" : "step limit"));
            CHECK_F(models[0].state, 1, 0); CHECK_F(models[1].state, 2, 0);
            CHECK_U64(models[0].time, 0); CHECK_U64(models[1].time, 0);
            CHECK_U64(tempo_runtime_statistics(r).accepted_steps, 0);
            CHECK(tempo_runtime_peek(r)==NULL);
        }
        CHECK_U64(tempo_runtime_statistics(r).state_bytes, 0);
        tempo_runtime_free(r); tempo_plan_free(p);
    }
    /* Reset/destroy with an inner trial, after coarse rejection, and after
     * midpoint acceptance must release both checkpoint levels exactly once. */
    for (unsigned calls=1; calls<=5; calls++) {
        integrator models[] = {{.initial=1},{.initial=2}};
        tempo_plan_t *p = plan(500000000, 0); tempo_runtime_t *r = runtime(p, models, 1);
        tempo_numerical_config_t c = adaptive_configuration(order, .13);
        CHECK_I(tempo_runtime_start(r, tempo_numerical_policy(), &c), TEMPO_OK);
        for (unsigned i=0; i<calls; i++) CHECK_I(tempo_runtime_progress(r), TEMPO_PROGRESSED);
        tempo_progress_state_t clock; tempo_runtime_clocks(r, 0, &clock); CHECK_U64(clock.committed.time, 0);
        if (calls==4) { CHECK_F(models[0].state, 1.5, 1e-12); CHECK_F(models[1].state, 2.25, 1e-12); }
        if (calls%2) {
            CHECK_I(tempo_runtime_reset(r), TEMPO_OK);
            CHECK_F(models[0].state, 1, 0); CHECK_U64(tempo_runtime_statistics(r).state_bytes, 0);
            CHECK_I(tempo_runtime_run(r), TEMPO_COMPLETE);
        }
        tempo_runtime_free(r);
        CHECK_U64(models[0].saves, models[0].releases); CHECK_U64(models[1].saves, models[1].releases);
        tempo_plan_free(p);
    }
}
static void adaptive_end_cap_and_growth(void)
{
    uint32_t order[] = {0,1};
    for (unsigned growth=0; growth<2; growth++) {
        integrator models[] = {{.initial=1},{.initial=2}};
        tempo_time_t end = growth ? 1500000000 : 600000000;
        tempo_plan_t *p = plan(end, 0); tempo_runtime_t *r = runtime(p, models, 1);
        tempo_numerical_config_t c = adaptive_configuration(order, 10);
        if (growth) c.step = 250000000;
        CHECK_I(tempo_runtime_start(r, tempo_numerical_policy(), &c), TEMPO_OK);
        CHECK_I(tempo_runtime_run(r), TEMPO_COMPLETE);
        CHECK_U64(models[0].time, end); CHECK_U64(models[1].time, end);
        size_t count; const tempo_observation_t *observations = tempo_runtime_observations(r, &count);
        const tempo_time_t expected_growth[] = {250000000,750000000,1250000000,1500000000};
        const tempo_time_t expected_cap[] = {500000000,600000000};
        unsigned accepted = 0;
        for (size_t i=0; i<count; i++) if (observations[i].kind == TEMPO_OBS_ERROR_ESTIMATE) {
            if (accepted < (growth ? 4u : 2u))
                CHECK_U64(observations[i].tag.time, growth ? expected_growth[accepted] : expected_cap[accepted]);
            accepted++;
        }
        CHECK_U64(accepted, growth ? 4 : 2);
        if (!growth) { CHECK_F(models[0].state, 2.33015625, 1e-12); CHECK_F(models[1].state, 2.8378125, 1e-12); }
        tempo_runtime_free(r); tempo_plan_free(p);
    }
}
static void adaptive_partial_failure_cleanup(void)
{
    for (unsigned failure=0; failure<3; failure++) {
        uint32_t order[] = {0,1};
        integrator models[] = {{.initial=1},{.initial=2}};
        if (failure==0) models[1].fail_save_number = 2;
        if (failure==1) models[1].fail = true;
        if (failure==2) models[0].fail_reset = true;
        tempo_plan_t *p = plan(500000000, 0); tempo_runtime_t *r = runtime(p, models, 1);
        tempo_numerical_config_t c = adaptive_configuration(order, .13);
        CHECK_I(tempo_runtime_start(r, tempo_numerical_policy(), &c), TEMPO_OK);
        if (failure==2) {
            CHECK_I(tempo_runtime_progress(r), TEMPO_PROGRESSED);
            CHECK_I(tempo_runtime_reset(r), TEMPO_ERR_PARTICIPANT);
        } else {
            CHECK_I(tempo_runtime_run(r), TEMPO_ERR_PARTICIPANT);
            CHECK_F(models[0].state, 1, 0); CHECK_F(models[1].state, 2, 0);
        }
        CHECK_U64(tempo_runtime_statistics(r).state_bytes, 0);
        CHECK(tempo_runtime_trial(r)==NULL);
        tempo_runtime_free(r);
        CHECK_U64(models[0].saves, models[0].releases); CHECK_U64(models[1].saves, models[1].releases);
        tempo_plan_free(p);
    }
}
static void manual_sweep(tempo_runtime_t *r, tempo_trial_t *t, tempo_time_t start, tempo_time_t end)
{
    tempo_sample_view_t *v = NULL;
    CHECK_I(tempo_sample_view_capture(r, &v), TEMPO_OK);
    for (uint32_t i=0; i<2; i++) {
        CHECK_I(tempo_sample_view_bind(r, v, i, start, end), TEMPO_OK);
        tempo_step_result_t result;
        CHECK_I(tempo_trial_advance(t, i, &result), TEMPO_OK);
    }
    tempo_sample_view_free(v);
}
static void nested_effect_ownership(void)
{
    uint32_t order[] = {0,1}; integrator models[] = {{.initial=1,.timer=true},{.initial=2}};
    tempo_plan_t *p = plan(500000000, 0); tempo_runtime_t *r = runtime(p, models, 1);
    tempo_numerical_config_t c = configuration(TEMPO_JACOBI, false, order);
    CHECK_I(tempo_runtime_start(r, tempo_numerical_policy(), &c), TEMPO_OK);
    tempo_trial_t *outer=NULL, *child=NULL;
    CHECK_I(tempo_trial_begin(r, 500000000, &outer), TEMPO_OK);
    CHECK_I(tempo_trial_begin(r, 250000000, &child), TEMPO_OK);
    CHECK_I(tempo_trial_discard(outer), TEMPO_ERR_STATE); /* cannot pop parent */
    manual_sweep(r, child, 0, 250000000);
    CHECK_I(tempo_trial_accept(child), TEMPO_OK);
    CHECK_U64(tempo_trial_effect_count(outer), 1); CHECK(tempo_runtime_peek(r)==NULL);
    CHECK_I(tempo_trial_begin(r, 500000000, &child), TEMPO_OK);
    manual_sweep(r, child, 250000000, 500000000);
    CHECK_I(tempo_trial_discard(child), TEMPO_OK);
    CHECK_U64(tempo_trial_effect_count(outer), 1);
    CHECK_F(models[0].state, 1.5, 1e-12); CHECK_F(models[1].state, 2.25, 1e-12);
    CHECK_I(tempo_trial_discard(outer), TEMPO_OK);
    CHECK_F(models[0].state, 1, 0); CHECK_F(models[1].state, 2, 0);
    CHECK(tempo_runtime_peek(r)==NULL); CHECK_U64(tempo_runtime_statistics(r).state_bytes, 0);
    CHECK_I(tempo_trial_begin(r, 500000000, &outer), TEMPO_OK);
    CHECK_I(tempo_trial_begin(r, 500000000, &child), TEMPO_OK);
    manual_sweep(r, child, 0, 500000000);
    CHECK_I(tempo_trial_accept(child), TEMPO_OK);
    CHECK(tempo_runtime_peek(r)==NULL);
    CHECK_I(tempo_trial_accept(outer), TEMPO_OK);
    CHECK(tempo_runtime_peek(r)); CHECK_U64(tempo_runtime_statistics(r).pending_peak, 1);
    tempo_runtime_free(r); tempo_plan_free(p);
}
static void numerical_end_boundary(void)
{
    uint32_t order[] = {0,1};
    for (unsigned adaptive=0; adaptive<2; adaptive++) {
        integrator models[] = {{.initial=1},{.initial=2}};
        tempo_plan_t *p = plan(500000000, 0); tempo_runtime_t *r = runtime(p, models, 1);
        tempo_numerical_config_t c = adaptive ? adaptive_configuration(order, .13) : configuration(TEMPO_JACOBI, false, order);
        tempo_payload_t value = {.type = TEMPO_TYPE_FLOAT64, .scalar.f64=99};
        CHECK_I(tempo_runtime_inject(r, 0, 0, tempo_tag(500000000, 0), &value), TEMPO_OK);
        CHECK_I(tempo_runtime_start(r, tempo_numerical_policy(), &c), TEMPO_OK);
        CHECK_I(tempo_runtime_run(r), TEMPO_COMPLETE);
        CHECK_F(models[0].state, adaptive ? 2.0625 : 2, 1e-12);
        CHECK_U64(tempo_runtime_statistics(r).events, 0);
        const tempo_message_t *m = tempo_runtime_peek(r); CHECK(m);
        if (m) { CHECK_U64(m->receive.time, 500000000); CHECK_F(m->value.scalar.f64,99,0); }
        tempo_runtime_free(r); tempo_plan_free(p);
    }
}
static void trial_depth_limit(void)
{
    uint32_t order[] = {0,1}; integrator models[] = {{.initial=1},{.initial=2}};
    tempo_plan_t *p = plan(500000000, 0); tempo_runtime_t *r = runtime(p, models, 1);
    tempo_numerical_config_t c = configuration(TEMPO_JACOBI, false, order);
    CHECK_I(tempo_runtime_start(r, tempo_numerical_policy(), &c), TEMPO_OK);
    tempo_trial_t *t = NULL;
    for (unsigned i=0; i<64; i++) CHECK_I(tempo_trial_begin(r, 500000000, &t), TEMPO_OK);
    CHECK_I(tempo_trial_begin(r, 500000000, &t), TEMPO_ERR_OVERFLOW);
    CHECK(strstr(tempo_runtime_error(r), "depth limit"));
    tempo_runtime_free(r);
    CHECK_U64(models[0].saves, models[0].releases); CHECK_U64(models[1].saves, models[1].releases);
    tempo_plan_free(p);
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
    RUN(adaptive_exact_table); RUN(adaptive_all_couplings); RUN(adaptive_limits_and_reset); RUN(adaptive_end_cap_and_growth);
    RUN(adaptive_partial_failure_cleanup); RUN(nested_effect_ownership); RUN(numerical_end_boundary); RUN(trial_depth_limit);
    return TEST_RESULT();
}
