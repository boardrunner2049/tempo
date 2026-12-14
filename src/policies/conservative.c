/* Conservative reference policy uses only installed public runtime services. */
#include "tempo/runtime.h"
#include <stdio.h>
#include <stdlib.h>

typedef struct {
    tempo_runtime_t *runtime;
    tempo_conservative_config_t config;
    uint32_t cursor, stalled;
} conservative_state;
static int describe(const void *opaque, tempo_policy_requirements_t *out)
{
    const tempo_conservative_config_t *cfg = opaque;
    if (!cfg || cfg->abi_version != TEMPO_ABI_V2 || cfg->struct_size != sizeof(*cfg) ||
        !cfg->window || cfg->window == TEMPO_TIME_NEVER || !cfg->stall_limit) return TEMPO_ERR_CONFIG;
    *out = (tempo_policy_requirements_t){ TEMPO_V2_INIT(tempo_policy_requirements_t),
        .communication_kinds = 1u << TEMPO_COMM_EVENT };
    return TEMPO_OK;
}
static int validate(tempo_runtime_t *r, const void *opaque)
{
    const tempo_conservative_config_t *cfg = opaque;
    const tempo_plan_t *plan = tempo_runtime_plan(r);
    for (uint32_t i = 0; i < tempo_plan_n_participants(plan); i++) {
        tempo_capabilities_v2_t caps;
        tempo_runtime_capabilities(r, i, &caps);
        uint64_t f = caps.features;
        const char *missing = NULL;
        bool incoming = false;
        for (uint32_t route_id = 0; route_id < tempo_plan_n_routes(plan); route_id++) {
            tempo_route_t route;
            tempo_plan_route(plan, route_id, &route);
            if (route.dst_participant == i) { incoming = true; break; }
        }
        /* Unconnected declared ports are not unresolved producer channels.
         * Initial ingress is already queued; private early boundaries are
         * registered before the next grant. Do not demand a channel promise
         * merely because an adapter exposes unused inputs. */
        if ((f & TEMPO_FEATURE_VARIABLE_STEP) || caps.fixed_step) {
            if (!(f & TEMPO_FEATURE_VARIABLE_STEP)) missing = "VARIABLE_STEP (fixed interval adapters require another compatible region)";
            else if (!(f & TEMPO_FEATURE_PRE_EVENT)) missing = "PRE_EVENT for exact and half-open end boundaries";
            else if (incoming) {
                if (!(f & TEMPO_FEATURE_EVENT)) missing = "EVENT reaction";
                else if (!(f & (TEMPO_FEATURE_OUTPUT_BOUND | TEMPO_FEATURE_REGISTERED_WORK)))
                    missing = "OUTPUT_BOUND or REGISTERED_WORK to close input boundaries; opaque zero-lookahead cycles need restoration";
            }
        } else if (!(f & TEMPO_FEATURE_EVENT) || !(f & TEMPO_FEATURE_REGISTERED_WORK))
            missing = "registered event work or a supported advance contract";
        if (missing) {
            char error[384];
            snprintf(error, sizeof(error), "conservative policy: participant '%s' lacks %s", tempo_plan_participant_name(plan, i), missing);
            return tempo_runtime_fail(r, TEMPO_ERR_UNSUPPORTED, error);
        }
    }
    return tempo_runtime_enable_coordination(r, cfg->provider);
}
static int create(tempo_runtime_t *r, const void *opaque, void **out)
{
    conservative_state *s = calloc(1, sizeof(*s));
    if (!s) return TEMPO_ERR_NO_MEMORY;
    s->runtime = r; s->config = *(const tempo_conservative_config_t *)opaque;
    *out = s; return TEMPO_OK;
}
static int stalled(conservative_state *s)
{
    if (++s->stalled < s->config.stall_limit) return TEMPO_PROGRESSED;
    const tempo_plan_t *p = tempo_runtime_plan(s->runtime);
    char error[512];
    const tempo_message_t *m = tempo_runtime_peek(s->runtime);
    if (tempo_plan_n_routes(p)) {
        tempo_route_t route;
        tempo_plan_route(p, 0, &route);
        tempo_bound_t bound;
        tempo_runtime_connection_bound(s->runtime, 0, &bound);
        snprintf(error, sizeof(error),
            "conservative progress failure: '%s' -> '%s' connection %u bound %llu:%u (%s); pending boundary %llu:%u; need valid closure or restoration",
            tempo_plan_participant_name(p, route.src_participant), tempo_plan_participant_name(p, route.dst_participant),
            route.connection_id, (unsigned long long)bound.tag.time, bound.tag.microstep,
            bound.known ? (bound.phase == TEMPO_CLOSED_BOUNDARY ? "closed" : "open") : "unknown",
            (unsigned long long)(m ? m->receive.time : TEMPO_TIME_NEVER), m ? m->receive.microstep : 0);
    } else {
        tempo_progress_state_t clock;
        tempo_runtime_clocks(s->runtime, 0, &clock);
        snprintf(error, sizeof(error), "conservative progress failure: participant '%s' blocked at %llu:%u, requested %llu:%u; no incoming work can resolve the wait",
            tempo_plan_participant_name(p, 0), (unsigned long long)clock.reached.reached.time, clock.reached.reached.microstep,
            (unsigned long long)clock.requested.desired.time, clock.requested.desired.microstep);
    }
    return tempo_runtime_fail(s->runtime, TEMPO_ERR_STATE, error);
}
static int progress(void *opaque, uint32_t budget)
{
    conservative_state *s = opaque;
    const tempo_plan_t *plan = tempo_runtime_plan(s->runtime);
    uint32_t n = tempo_plan_n_participants(plan);
    for (uint32_t unit = 0; unit < budget; unit++) {
        int rc = tempo_runtime_dispatch(s->runtime);
        if (rc < 0) return rc;
        if (rc == TEMPO_PROGRESSED) { s->stalled = 0; continue; }
        if (tempo_runtime_completion(s->runtime) == TEMPO_COMPLETE) return TEMPO_COMPLETE;
        if (tempo_runtime_at_limit(s->runtime)) { s->stalled=0; return TEMPO_WAITING; }
        bool moved = false;
        for (uint32_t tried = 0; tried < n; tried++) {
            uint32_t id = s->cursor++ % n;
            tempo_capabilities_v2_t caps;
            tempo_progress_state_t clock;
            tempo_runtime_capabilities(s->runtime, id, &caps);
            tempo_runtime_clocks(s->runtime, id, &clock);
            if (!(caps.features & TEMPO_FEATURE_VARIABLE_STEP) || clock.reached.reason == TEMPO_FINISHED ||
                clock.reached.reached.time >= tempo_runtime_limit(s->runtime)) continue;
            if (clock.requested.request_id == UINT64_MAX) return tempo_runtime_fail(s->runtime, TEMPO_ERR_OVERFLOW, "request ID exhausted");
            tempo_time_t target = tempo_time_min(tempo_time_add(clock.reached.reached.time, s->config.window), tempo_runtime_limit(s->runtime));
            const tempo_message_t *next = tempo_runtime_peek(s->runtime);
            if (next && next->receive.time > clock.reached.reached.time && next->receive.time < target) target = next->receive.time;
            tempo_time_request_t request = {.request_id = clock.requested.request_id + 1, .desired = {target, 0, 0}};
            if ((rc = tempo_runtime_request(s->runtime, id, &request)) != TEMPO_OK) return rc < 0 ? rc : TEMPO_ERR_STATE;
            tempo_time_grant_t grant;
            rc = tempo_runtime_grant(s->runtime, id, &grant);
            if (rc < 0) return rc;
            if (rc == TEMPO_WAITING) continue;
            tempo_step_result_t result;
            rc = tempo_runtime_advance(s->runtime, id, &grant, &result);
            if (rc < 0) return rc;
            if (rc == TEMPO_PROGRESSED) { moved = true; break; }
        }
        if (moved) s->stalled = 0;
        else if ((rc = stalled(s)) < 0) return rc;
    }
    return TEMPO_PROGRESSED;
}
static int reset(void *opaque)
{
    conservative_state *s = opaque; s->cursor = s->stalled = 0; return TEMPO_OK;
}
static void destroy(void *opaque) { free(opaque); }
const tempo_policy_t *tempo_conservative_policy(void)
{
    static const tempo_policy_t policy = { TEMPO_V2_INIT(tempo_policy_t), .name = "conservative",
        .describe_requirements = describe, .validate = validate, .create = create,
        .progress = progress, .reset = reset, .destroy = destroy };
    return &policy;
}
