#include "tempo/numerical.h"
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

typedef struct numerical_policy {
    tempo_runtime_t *runtime;
    tempo_numerical_config_t cfg;
    uint32_t *order, n, cursor, iteration;
    uint8_t *coupled;
    tempo_trial_t *trial;
    tempo_sample_view_t *guess, *working;
    tempo_time_t time, endpoint;
    bool done;
} numerical_policy_t;

static int describe(const void *configuration, tempo_policy_requirements_t *req)
{
    const tempo_numerical_config_t *c = configuration;
    if (!c || c->abi_version != TEMPO_ABI_V2 || c->struct_size != sizeof(*c) ||
        (c->coupling != TEMPO_JACOBI && c->coupling != TEMPO_GAUSS_SEIDEL) || c->iterative > 1 || c->algebraic > 1 ||
        (!c->algebraic && (!c->step || c->step == TEMPO_TIME_NEVER)) ||
        (c->algebraic && !c->iterative) ||
        (c->iterative && (!c->max_iterations || !isfinite(c->absolute_tolerance) ||
          c->absolute_tolerance <= 0 || !isfinite(c->relative_tolerance) || c->relative_tolerance < 0)))
        return TEMPO_ERR_CONFIG;
    req->participant_features = TEMPO_FEATURE_CONSTANT_INPUT | TEMPO_FEATURE_RESTORE_COMPLETE |
        TEMPO_FEATURE_STAGED_EFFECTS | (c->algebraic ? TEMPO_FEATURE_EVALUATE : (TEMPO_FEATURE_VARIABLE_STEP | TEMPO_FEATURE_PRE_EVENT));
    req->communication_kinds = 1u << TEMPO_COMM_SAMPLED;
    return TEMPO_OK;
}
static int validate(tempo_runtime_t *r, const void *configuration)
{
    const tempo_numerical_config_t *c = configuration;
    const tempo_plan_t *plan = tempo_runtime_plan(r);
    uint32_t n = tempo_plan_n_participants(plan);
    if (!n || (c->order_count && (!c->order || c->order_count != n)) ||
        (c->coupling == TEMPO_GAUSS_SEIDEL && c->order_count != n))
        return tempo_runtime_fail(r, TEMPO_ERR_CONFIG, "numerical policy: Gauss-Seidel requires an explicit complete participant order");
    for (uint32_t i = 0; i < c->order_count; i++) {
        if (c->order[i] >= n) return tempo_runtime_fail(r, TEMPO_ERR_CONFIG, "numerical policy: invalid participant order");
        for (uint32_t j = 0; j < i; j++) if (c->order[i] == c->order[j])
            return tempo_runtime_fail(r, TEMPO_ERR_CONFIG, "numerical policy: duplicate participant in order");
    }
    for (uint32_t i = 0; i < tempo_plan_n_routes(plan); i++) {
        tempo_route_t route;
        tempo_plan_route(plan, i, &route);
        if (route.delay || (route.type != TEMPO_TYPE_FLOAT64 && route.type != TEMPO_TYPE_FLOAT32)) {
            char message[256];
            snprintf(message, sizeof(message), "numerical policy connection %u: requires zero-delay floating sampled coupling; delayed signal history resolver unavailable", i);
            return tempo_runtime_fail(r, TEMPO_ERR_UNSUPPORTED, message);
        }
    }
    tempo_runtime_config_t runtime_cfg = tempo_runtime_configuration(r);
    for (uint32_t i = 0; i < n; i++) {
        tempo_capabilities_v2_t caps;
        tempo_runtime_capabilities(r, i, &caps);
        if (!c->algebraic && (c->step % caps.resolution ||
            (runtime_cfg.end - runtime_cfg.start) % caps.resolution)) {
            char message[256];
            snprintf(message, sizeof(message), "numerical policy participant '%s': step/end conflicts with resolution", tempo_plan_participant_name(plan, i));
            return tempo_runtime_fail(r, TEMPO_ERR_CONFIG, message);
        }
    }
    if (tempo_runtime_peek(r)) return tempo_runtime_fail(r, TEMPO_ERR_UNSUPPORTED,
        "numerical policy: registered exact events require the hybrid director");
    return TEMPO_OK;
}
static void clear_views(numerical_policy_t *p)
{
    tempo_sample_view_free(p->guess); tempo_sample_view_free(p->working);
    p->guess = p->working = NULL;
}
static void destroy(void *self)
{
    numerical_policy_t *p = self;
    if (!p) return;
    if (p->trial && tempo_runtime_trial(p->runtime) == p->trial) tempo_trial_discard(p->trial);
    clear_views(p); free(p->order); free(p->coupled); free(p);
}
static int create(tempo_runtime_t *r, const void *configuration, void **out)
{
    numerical_policy_t *p = calloc(1, sizeof(*p));
    if (!p) return TEMPO_ERR_NO_MEMORY;
    *out = p; p->runtime = r; p->cfg = *(const tempo_numerical_config_t *)configuration;
    const tempo_plan_t *plan = tempo_runtime_plan(r);
    p->n = tempo_plan_n_participants(plan);
    p->time = tempo_runtime_configuration(r).start;
    p->order = calloc(p->n, sizeof(*p->order));
    uint32_t outputs = tempo_plan_n_output_slots(plan);
    p->coupled = calloc(outputs ? outputs : 1, 1);
    if (!p->order || !p->coupled) return TEMPO_ERR_NO_MEMORY;
    for (uint32_t i = 0; i < p->n; i++) p->order[i] = p->cfg.order_count ? p->cfg.order[i] : i;
    p->cfg.order = p->order; p->cfg.order_count = p->n;
    for (uint32_t i = 0; i < tempo_plan_n_routes(plan); i++) {
        tempo_route_t route; tempo_plan_route(plan, i, &route);
        p->coupled[route.src_global] = 1;
    }
    return TEMPO_OK;
}
static int reset(void *self)
{
    numerical_policy_t *p = self;
    /* Runtime already discarded the trial and reset model state. */
    p->trial = NULL; clear_views(p);
    p->time = tempo_runtime_configuration(p->runtime).start;
    p->cursor = p->iteration = 0; p->done = false;
    return TEMPO_OK;
}
static int abort_trial(numerical_policy_t *p, int code, const char *message)
{
    int restored = p->trial ? tempo_trial_discard(p->trial) : TEMPO_OK;
    p->trial = NULL; clear_views(p);
    return tempo_runtime_fail(p->runtime, restored < 0 ? restored : code, message);
}
static int progress(void *self, uint32_t budget)
{
    numerical_policy_t *p = self;
    tempo_runtime_t *r = p->runtime;
    tempo_time_t end = tempo_runtime_configuration(r).end;
    if (p->done || p->time >= end) return TEMPO_COMPLETE;
    while (budget--) {
        int rc;
        if (!p->trial) {
            p->endpoint = p->cfg.algebraic ? p->time :
                p->time + (p->cfg.step < end - p->time ? p->cfg.step : end - p->time);
            rc = tempo_trial_begin(r, p->endpoint, &p->trial);
            if (rc < 0) return rc;
            if ((rc = tempo_sample_view_capture(r, &p->guess)) < 0 ||
                (rc = tempo_sample_view_capture(r, &p->working)) < 0)
                return abort_trial(p, rc, "numerical policy: cannot allocate frozen input view");
            p->cursor = 0; p->iteration = 1;
        }
        uint32_t id = p->order[p->cursor];
        rc = tempo_sample_view_bind(r, p->cfg.coupling == TEMPO_JACOBI ? p->guess : p->working,
                                    id, p->time, p->endpoint);
        if (rc < 0) return abort_trial(p, rc, "numerical policy: input binding failed");
        if (p->cfg.algebraic) rc = tempo_trial_evaluate(p->trial, id);
        else {
            tempo_step_result_t result;
            rc = tempo_trial_advance(p->trial, id, &result);
            if (rc == TEMPO_OK && (result.reason != TEMPO_TARGET_REACHED || result.reached.time != p->endpoint))
                return abort_trial(p, TEMPO_ERR_UNSUPPORTED, "numerical policy: early boundary requires hybrid trial recovery");
        }
        if (rc < 0) return abort_trial(p, rc, "numerical policy: trial callback failed");
        if (p->cfg.coupling == TEMPO_GAUSS_SEIDEL && (rc = tempo_sample_view_refresh(p->working, id)) < 0)
            return abort_trial(p, rc, "numerical policy: invalid candidate output");
        if (++p->cursor < p->n) continue;
        tempo_sample_view_t *candidate = NULL;
        if ((rc = tempo_sample_view_capture(r, &candidate)) < 0)
            return abort_trial(p, rc, "numerical policy: cannot retain candidates");
        double residual = 0; uint32_t worst = TEMPO_ID_ANY;
        if (p->cfg.iterative) {
            uint32_t n = tempo_plan_n_output_slots(tempo_runtime_plan(r));
            for (uint32_t i = 0; i < n; i++) if (p->coupled[i]) {
                tempo_payload_t a, b;
                tempo_sample_view_value(candidate, i, &a, NULL);
                tempo_sample_view_value(p->guess, i, &b, NULL);
                double x = a.type == TEMPO_TYPE_FLOAT64 ? a.scalar.f64 : a.scalar.f32;
                double y = b.type == TEMPO_TYPE_FLOAT64 ? b.scalar.f64 : b.scalar.f32;
                double scale = p->cfg.absolute_tolerance + p->cfg.relative_tolerance * fmax(fabs(x), fabs(y));
                double difference = fabs(x-y) / scale;
                if (!isfinite(scale) || !isfinite(difference)) { residual = INFINITY; worst = i; break; }
                if (difference > residual) { residual = difference; worst = i; }
            }
        }
        tempo_trial_residual(p->trial, p->iteration, residual);
        if (residual <= 1) {
            tempo_sample_view_free(candidate);
            rc = tempo_trial_accept(p->trial);
            if (rc < 0) return abort_trial(p, rc, "numerical policy: acceptance failed");
            p->trial = NULL; clear_views(p); p->time = p->endpoint;
            if (p->cfg.algebraic) p->done = true;
            if (p->done || p->time >= end) return TEMPO_COMPLETE;
        } else {
            if (p->iteration >= p->cfg.max_iterations || !isfinite(residual)) {
                char message[256];
                const tempo_port_desc_t *port = tempo_plan_port(tempo_runtime_plan(r), TEMPO_PORT_OUTPUT, worst);
                snprintf(message, sizeof(message), "numerical policy: nonconvergence after %u iterations; worst output %s.%s, residual %.9g", p->iteration, port ? tempo_plan_participant_name(tempo_runtime_plan(r), port->participant_id) : "unknown", port ? port->name : "unknown", residual);
                tempo_sample_view_free(candidate);
                return abort_trial(p, TEMPO_ERR_NON_CONVERGENT, message);
            }
            clear_views(p); p->guess = candidate;
            if ((rc = tempo_sample_view_capture(r, &p->working)) < 0 ||
                (rc = tempo_trial_rewind(p->trial)) < 0)
                return abort_trial(p, rc, "numerical policy: retry restoration failed");
            p->iteration++; p->cursor = 0;
        }
    }
    return TEMPO_PROGRESSED;
}
const tempo_policy_t *tempo_numerical_policy(void)
{
    static const tempo_policy_t policy = { TEMPO_V2_INIT(tempo_policy_t), .name = "numerical",
        .describe_requirements = describe, .validate = validate, .create = create,
        .progress = progress, .reset = reset, .destroy = destroy };
    return &policy;
}
