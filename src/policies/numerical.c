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
    tempo_trial_t *trial, *outer;
    tempo_sample_view_t *guess, *working, *coarse;
    tempo_time_t time, endpoint, macro_start, macro_end, proposed_step, grid;
    uint32_t adaptive_stage, attempts;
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
    if (c->step_control != TEMPO_STEP_FIXED && c->step_control != TEMPO_STEP_DOUBLING)
        return TEMPO_ERR_CONFIG;
    if (c->step_control == TEMPO_STEP_DOUBLING &&
        (c->algebraic || !c->min_step || c->min_step > c->step || c->step > c->max_step ||
         c->max_step == TEMPO_TIME_NEVER || !isfinite(c->error_absolute_tolerance) ||
         c->error_absolute_tolerance <= 0 || !isfinite(c->error_relative_tolerance) ||
         c->error_relative_tolerance < 0)) return TEMPO_ERR_CONFIG;
    req->participant_features = TEMPO_FEATURE_CONSTANT_INPUT | TEMPO_FEATURE_RESTORE_COMPLETE |
        TEMPO_FEATURE_STAGED_EFFECTS | (c->algebraic ? TEMPO_FEATURE_EVALUATE : (TEMPO_FEATURE_VARIABLE_STEP | TEMPO_FEATURE_PRE_EVENT));
    req->communication_kinds = 1u << TEMPO_COMM_SAMPLED;
    return TEMPO_OK;
}
/* Twice the least common resolution admits two equal positive substeps. */
static int step_grid(tempo_runtime_t *r, tempo_time_t *grid)
{
    tempo_time_t common = 1;
    for (uint32_t i = 0; i < tempo_plan_n_participants(tempo_runtime_plan(r)); i++) {
        tempo_capabilities_v2_t caps; tempo_runtime_capabilities(r, i, &caps);
        tempo_time_t a = common, b = caps.resolution;
        while (b) { tempo_time_t remainder = a % b; a = b; b = remainder; }
        tempo_time_t factor = caps.resolution / a;
        if (common > (TEMPO_TIME_NEVER - 1) / 2 / factor)
            return tempo_runtime_fail(r, TEMPO_ERR_OVERFLOW, "adaptive policy: common half-step resolution overflows time domain");
        common *= factor;
    }
    *grid = 2 * common;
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
    if (c->step_control == TEMPO_STEP_DOUBLING) {
        tempo_time_t grid;
        int rc = step_grid(r, &grid);
        if (rc < 0) return rc;
        if (c->step % grid || c->min_step % grid || c->max_step % grid ||
            (runtime_cfg.end - runtime_cfg.start) % grid)
            return tempo_runtime_fail(r, TEMPO_ERR_CONFIG,
                "adaptive policy: step/minimum/maximum/end must admit two equal resolution-aligned half-steps");
        bool numeric = false;
        for (uint32_t i = 0; i < tempo_plan_n_output_slots(plan); i++) {
            tempo_type_t type = tempo_plan_port(plan, TEMPO_PORT_OUTPUT, i)->type;
            numeric |= type == TEMPO_TYPE_FLOAT64 || type == TEMPO_TYPE_FLOAT32;
        }
        if (!numeric) return tempo_runtime_fail(r, TEMPO_ERR_CONFIG, "adaptive policy: no floating outputs selected for error estimation");
    }
    const tempo_message_t *pending = tempo_runtime_peek(r);
    if (pending && pending->receive.time < runtime_cfg.end) return tempo_runtime_fail(r, TEMPO_ERR_UNSUPPORTED,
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
    if (p->outer && tempo_runtime_trial(p->runtime) == p->outer) tempo_trial_discard(p->outer);
    tempo_sample_view_free(p->coarse);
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
    p->proposed_step = p->cfg.step;
    if (p->cfg.step_control == TEMPO_STEP_DOUBLING) {
        int rc = step_grid(r, &p->grid); if (rc < 0) return rc;
    }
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
    p->trial = p->outer = NULL; clear_views(p);
    tempo_sample_view_free(p->coarse); p->coarse = NULL;
    p->time = tempo_runtime_configuration(p->runtime).start;
    p->cursor = p->iteration = p->attempts = p->adaptive_stage = 0; p->done = false;
    p->proposed_step = p->cfg.step;
    return TEMPO_OK;
}
static int abort_trial(numerical_policy_t *p, int code, const char *message)
{
    int restored = p->trial ? tempo_trial_discard(p->trial) : TEMPO_OK;
    p->trial = NULL;
    if (p->outer) { int rc = tempo_trial_discard(p->outer); if (rc < 0) restored = rc; }
    p->outer = NULL;
    tempo_sample_view_free(p->coarse); p->coarse = NULL;
    clear_views(p);
    return tempo_runtime_fail(p->runtime, restored < 0 ? restored : code, message);
}
static double difference(numerical_policy_t *p, const tempo_sample_view_t *candidate,
                         const tempo_sample_view_t *guess, bool accuracy, uint32_t *worst)
{
    double residual = 0;
    uint32_t n = tempo_plan_n_output_slots(tempo_runtime_plan(p->runtime));
    double atol = accuracy ? p->cfg.error_absolute_tolerance : p->cfg.absolute_tolerance;
    double rtol = accuracy ? p->cfg.error_relative_tolerance : p->cfg.relative_tolerance;
    *worst = TEMPO_ID_ANY;
    for (uint32_t i = 0; i < n; i++) {
        tempo_payload_t a, b;
        tempo_sample_view_value(candidate, i, &a, NULL);
        if (accuracy ? (a.type != TEMPO_TYPE_FLOAT64 && a.type != TEMPO_TYPE_FLOAT32) : !p->coupled[i]) continue;
        tempo_sample_view_value(guess, i, &b, NULL);
        double x = a.type == TEMPO_TYPE_FLOAT64 ? a.scalar.f64 : a.scalar.f32;
        double y = b.type == TEMPO_TYPE_FLOAT64 ? b.scalar.f64 : b.scalar.f32;
        double scale = atol + rtol * fmax(fabs(x), fabs(y));
        double delta = fabs(x-y) / scale;
        if (!isfinite(scale) || !isfinite(delta)) { *worst = i; return INFINITY; }
        if (delta > residual) { residual = delta; *worst = i; }
    }
    return residual;
}
/* Inner sweep has just been accepted into the still-restorable outer trial.
 * Captured values survive rewinds and retain the half-step midpoint exchange. */
static int adaptive_sweep(numerical_policy_t *p, tempo_sample_view_t *candidate)
{
    tempo_runtime_t *r = p->runtime;
    if (tempo_trial_effect_count(p->outer)) {
        tempo_sample_view_free(candidate);
        return abort_trial(p, TEMPO_ERR_UNSUPPORTED,
            "adaptive policy: exact effects require event-history isolation by a hybrid director");
    }
    if (p->adaptive_stage == 0) {
        p->coarse = candidate;
        int rc = tempo_trial_rewind(p->outer);
        if (rc < 0) return abort_trial(p, rc, "adaptive policy: coarse trial restoration failed");
        p->adaptive_stage = 1;
        return TEMPO_PROGRESSED;
    }
    if (p->adaptive_stage == 1) {
        tempo_sample_view_free(candidate);
        p->time = p->endpoint; p->adaptive_stage = 2;
        return TEMPO_PROGRESSED;
    }
    uint32_t worst;
    double error = difference(p, candidate, p->coarse, true, &worst);
    tempo_sample_view_free(candidate); tempo_sample_view_free(p->coarse); p->coarse = NULL;
    tempo_trial_error_estimate(p->outer, error);
    tempo_time_t duration = p->macro_end - p->macro_start;
    if (error <= 1) {
        int rc = tempo_trial_accept(p->outer);
        if (rc < 0) return abort_trial(p, rc, "adaptive policy: refined trial acceptance failed");
        p->outer = NULL; p->time = p->macro_end; p->attempts = 0;
        p->proposed_step = duration;
        if (error <= .25)
            p->proposed_step = duration > p->cfg.max_step / 2 ? p->cfg.max_step : 2 * duration;
        return TEMPO_PROGRESSED;
    }
    int rc = tempo_trial_discard(p->outer); p->outer = NULL; p->time = p->macro_start;
    if (rc < 0) return abort_trial(p, rc, "adaptive policy: rejected interval restoration failed");
    /* Round down only to satisfy integer half-step resolution. */
    tempo_time_t reduced = (duration / 2 / p->grid) * p->grid;
    if (p->attempts >= p->cfg.max_retries || reduced < p->cfg.min_step || !reduced || !isfinite(error)) {
        char message[256];
        const tempo_port_desc_t *port = tempo_plan_port(tempo_runtime_plan(r), TEMPO_PORT_OUTPUT, worst);
        snprintf(message, sizeof(message),
            "adaptive policy: tolerance unmet at step %llu ns, residual %.9g, output %s.%s; %s",
            (unsigned long long)duration, error,
            port ? tempo_plan_participant_name(tempo_runtime_plan(r), port->participant_id) : "unknown",
            port ? port->name : "unknown", p->attempts >= p->cfg.max_retries ? "retry limit" : "minimum/representable step limit");
        return abort_trial(p, TEMPO_ERR_NON_CONVERGENT, message);
    }
    p->attempts++; p->proposed_step = reduced;
    return TEMPO_PROGRESSED;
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
            if (p->cfg.step_control == TEMPO_STEP_DOUBLING) {
                if (!p->outer) {
                    tempo_time_t duration = p->proposed_step < end - p->time ? p->proposed_step : end - p->time;
                    if (!duration || duration % p->grid)
                        return abort_trial(p, TEMPO_ERR_NON_CONVERGENT,
                            "adaptive policy: remaining interval cannot form representable half-steps");
                    p->macro_start = p->time; p->macro_end = p->time + duration;
                    rc = tempo_trial_begin(r, p->macro_end, &p->outer);
                    if (rc < 0) return rc;
                    p->adaptive_stage = 0;
                }
                p->endpoint = p->adaptive_stage == 1 ? p->macro_start + (p->macro_end-p->macro_start)/2 : p->macro_end;
            } else p->endpoint = p->cfg.algebraic ? p->time :
                p->time + (p->cfg.step < end - p->time ? p->cfg.step : end - p->time);
            rc = tempo_trial_begin(r, p->endpoint, &p->trial);
            if (rc < 0) return abort_trial(p, rc, "numerical policy: cannot begin interval trial");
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
        if (p->cfg.iterative) residual = difference(p, candidate, p->guess, false, &worst);
        tempo_trial_residual(p->trial, p->iteration, residual);
        if (residual <= 1) {
            rc = tempo_trial_accept(p->trial);
            if (rc < 0) { tempo_sample_view_free(candidate); return abort_trial(p, rc, "numerical policy: acceptance failed"); }
            p->trial = NULL; clear_views(p);
            if (p->cfg.step_control == TEMPO_STEP_DOUBLING) {
                rc = adaptive_sweep(p, candidate);
                if (rc < 0) return rc;
            } else {
                tempo_sample_view_free(candidate); p->time = p->endpoint;
                if (p->cfg.algebraic) p->done = true;
            }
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
