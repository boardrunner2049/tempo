/* The same native integrator under four exchange/iteration combinations. */
#include <tempo/tempo.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

typedef struct {
    const tempo_adapter_context_t *context;
    double value;
    tempo_time_t time;
} integrator;
typedef struct { double value; tempo_time_t time; } state;
static int initialize(void *self, const tempo_adapter_context_t *ctx, tempo_capabilities_v2_t *actual)
{
    integrator *m = self; m->context = ctx; m->time = ctx->start.time;
    ctx->outputs[0].scalar.f64 = m->value;
    return TEMPO_OK;
}
static int advance(void *self, const tempo_time_grant_t *grant, tempo_step_result_t *result)
{
    integrator *m = self;
    m->value += (grant->allowed.time - m->time) * 1e-9 * m->context->inputs[0].scalar.f64;
    m->time = grant->allowed.time;
    m->context->outputs[0].scalar.f64 = m->value;
    *result = (tempo_step_result_t){ .request_id = grant->request_id, .reached = grant->allowed,
        .phase = TEMPO_PRE_EVENT, .reason = TEMPO_TARGET_REACHED };
    return TEMPO_OK;
}
static int save(void *self, void **token, size_t *bytes)
{
    integrator *m = self; state *s = malloc(sizeof(*s));
    if (!s) return TEMPO_ERR_NO_MEMORY;
    *s = (state){ m->value, m->time }; *token = s; *bytes = sizeof(*s);
    return TEMPO_OK;
}
static int restore(void *self, const void *token)
{
    integrator *m = self; const state *s = token;
    m->value = s->value; m->time = s->time;
    return TEMPO_OK;
}
static void release(void *self, void *token) { free(token); }
static const tempo_adapter_t adapter = { TEMPO_V2_INIT(tempo_adapter_t), .name = "integrator",
    .capabilities = { TEMPO_V2_INIT(tempo_capabilities_v2_t), .resolution = 1,
        .features = TEMPO_FEATURE_VARIABLE_STEP | TEMPO_FEATURE_PRE_EVENT | TEMPO_FEATURE_CONSTANT_INPUT |
            TEMPO_FEATURE_RESTORE_COMPLETE | TEMPO_FEATURE_STAGED_EFFECTS },
    .initialize = initialize, .advance = advance, .save_state = save,
    .restore_state = restore, .release_state = release };
int main(int argc, char **argv)
{
    bool gs = false, iterative = false, reverse = false, adaptive = false;
    for (int i = 1; i < argc; i++) {
        if (!strcmp(argv[i], "--gauss-seidel")) gs = true;
        else if (!strcmp(argv[i], "--iterate")) iterative = true;
        else if (!strcmp(argv[i], "--adaptive")) adaptive = true;
        else if (!strcmp(argv[i], "--reverse")) reverse = true;
        else { fprintf(stderr, "usage: native_numerical [--gauss-seidel] [--iterate] [--reverse] [--adaptive]\n"); return 2; }
    }
    tempo_federation_spec_t *spec = tempo_spec_new();
    tempo_plan_t *plan = NULL; tempo_runtime_t *runtime = NULL;
    int result = 1; uint32_t id;
    if (!spec) return 1;
#define REQUIRE(call) do { if ((call) < 0) goto cleanup; } while (0)
    REQUIRE(tempo_spec_set_policy(spec, "numerical"));
    REQUIRE(tempo_spec_set_end_time(spec, 500000000));
    REQUIRE(tempo_spec_add_participant(spec, "A", "integrator", &id));
    REQUIRE(tempo_spec_add_participant(spec, "B", "integrator", &id));
    for (uint32_t i = 0; i < 2; i++) {
        REQUIRE(tempo_spec_add_port(spec, i, "in", TEMPO_PORT_INPUT, TEMPO_TYPE_FLOAT64, 0, NULL));
        REQUIRE(tempo_spec_add_port(spec, i, "out", TEMPO_PORT_OUTPUT, TEMPO_TYPE_FLOAT64, 0, NULL));
    }
    tempo_connection_config_t connection = { TEMPO_V2_INIT(tempo_connection_config_t),
        .kind = TEMPO_COMM_SAMPLED, .sampling = TEMPO_SAMPLE_CONSTANT, .delay = 0 };
    REQUIRE(tempo_spec_connect(spec, "A.out", "B.in", &connection, NULL));
    REQUIRE(tempo_spec_connect(spec, "B.out", "A.in", &connection, NULL));
    tempo_diagnostics_t diagnostic;
    plan = tempo_compile(spec, &diagnostic);
    if (!plan) { fprintf(stderr, "%s\n", diagnostic.message); goto cleanup; }
    tempo_runtime_config_t config = { TEMPO_V2_INIT(tempo_runtime_config_t), .end = 500000000,
        .work_budget = 8, .max_microsteps = 100, .max_payload = 1024, .max_pending = 100 };
    runtime = tempo_runtime_new(plan, &config);
    if (!runtime) goto cleanup;
    integrator a = {.value = 1}, b = {.value = 2};
    REQUIRE(tempo_runtime_bind(runtime, 0, &adapter, &a));
    REQUIRE(tempo_runtime_bind(runtime, 1, &adapter, &b));
    uint32_t order[] = {reverse ? 1 : 0, reverse ? 0 : 1};
    tempo_numerical_config_t numerical = { TEMPO_V2_INIT(tempo_numerical_config_t),
        .coupling = gs ? TEMPO_GAUSS_SEIDEL : TEMPO_JACOBI, .iterative = iterative,
        .step = 500000000, .max_iterations = 100, .absolute_tolerance = 1e-10,
        .relative_tolerance = 1e-10, .order = order, .order_count = 2 };
    if (adaptive) {
        numerical.step_control = TEMPO_STEP_DOUBLING;
        numerical.min_step = 125000000; numerical.max_step = 500000000;
        numerical.max_retries = 8; numerical.error_absolute_tolerance = iterative || gs ? 1 : .13;
    }
    REQUIRE(tempo_runtime_start(runtime, tempo_numerical_policy(), &numerical));
    if (tempo_runtime_run(runtime) != TEMPO_COMPLETE) goto cleanup;
    printf("A=%.12g B=%.12g reached=%llu ns\n", a.value, b.value, (unsigned long long)a.time);
    double expected_a = iterative ? 8.0/3 : gs && reverse ? 2.25 : 2;
    double expected_b = iterative ? 10.0/3 : gs && !reverse ? 3 : 2.5;
    if (adaptive) {
        expected_a = 1; expected_b = 2;
        for (unsigned i=0; i<2; i++) {
            double old_a = expected_a, old_b = expected_b;
            if (iterative) {
                expected_a = (old_a + .25*old_b) / (1-.25*.25);
                expected_b = old_b + .25*expected_a;
            } else if (!gs) { expected_a = old_a + .25*old_b; expected_b = old_b + .25*old_a; }
            else if (!reverse) { expected_a += .25*expected_b; expected_b += .25*expected_a; }
            else { expected_b += .25*expected_a; expected_a += .25*expected_b; }
        }
    }
    result = fabs(a.value - expected_a) > 1e-8 || fabs(b.value - expected_b) > 1e-8;
cleanup:
    if (result && runtime) fprintf(stderr, "%s\n", tempo_runtime_error(runtime));
    tempo_runtime_free(runtime); tempo_plan_free(plan); tempo_spec_free(spec);
    return result;
}
