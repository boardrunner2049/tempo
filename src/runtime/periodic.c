#include "runtime_internal.h"

struct tempo_periodic_state {
    tempo_activation_t *activations; /* Indexed by participant; period=0 absent. */
    uint64_t *indices;
    tempo_time_t *next;
    uint8_t *held, *sampled_inputs, *sample_sources;
    tempo_sample_view_t *view;
    tempo_time_t view_time;
    bool initialized, sampled;
};

int tempo_activation_time(tempo_time_t period, tempo_time_t phase, uint64_t index, tempo_time_t *out)
{
    if (!out || !period || period == TEMPO_TIME_NEVER || phase >= period) return TEMPO_ERR_INVALID_ARG;
    if (index > (TEMPO_TIME_NEVER - 1 - phase) / period) return TEMPO_ERR_OVERFLOW;
    *out = phase + index * period;
    return TEMPO_OK;
}
static tempo_time_t following(const tempo_periodic_state_t *s, uint32_t id)
{
    tempo_time_t time;
    const tempo_activation_t *a = &s->activations[id];
    if (s->indices[id] == UINT64_MAX ||
        tempo_activation_time(a->period, a->phase, s->indices[id]+1, &time) < 0)
        return TEMPO_TIME_NEVER; /* Beyond every finite run end, never wrap. */
    return time;
}
void tempo__periodic_free(tempo_runtime_t *r)
{
    tempo_periodic_state_t *s = r->periodic;
    if (!s) return;
    tempo_sample_view_free(s->view);
    free(s->activations); free(s->indices); free(s->next); free(s->held); free(s->sampled_inputs); free(s->sample_sources); free(s);
    r->periodic = NULL;
}
int tempo__periodic_reset(tempo_runtime_t *r)
{
    tempo_periodic_state_t *s = r->periodic;
    if (!s) return TEMPO_OK;
    tempo_sample_view_free(s->view); s->view = NULL; s->initialized = false;
    s->view_time = TEMPO_TIME_NEVER;
    for (uint32_t id=0; id<r->plan->n_parts; id++) {
        const tempo_activation_t *a = &s->activations[id];
        s->next[id] = TEMPO_TIME_NEVER; s->indices[id] = 0;
        if (!a->period) continue;
        if (r->cfg.start > a->phase) {
            tempo_time_t delta = r->cfg.start - a->phase;
            s->indices[id] = delta/a->period + (delta%a->period != 0);
        }
        tempo_time_t first;
        int rc = tempo_activation_time(a->period, a->phase, s->indices[id], &first);
        if (rc == TEMPO_ERR_OVERFLOW) continue;
        if (rc < 0) return rc;
        if (first >= r->cfg.end) continue;
        s->next[id] = first;
        if ((rc = tempo__runtime_enqueue_activation(r, id, first)) < 0) return rc;
    }
    return tempo__periodic_before(r, NULL);
}
int tempo_runtime_enable_periodic(tempo_runtime_t *r, const tempo_periodic_config_t *c)
{
    if (!r || !c || c->abi_version != TEMPO_ABI_V2 || c->struct_size != sizeof(*c) ||
        !c->activations || !c->count || c->sample_phase != TEMPO_SAMPLE_BEFORE_INSTANT) return TEMPO_ERR_CONFIG;
    if (r->failure) return r->failure;
    if (r->n_event_directors) return tempo__runtime_fail(r,TEMPO_ERR_UNSUPPORTED,"event composite requires a registered-event parent director");
    if (r->speculation || r->started || r->initializing || r->in_callback || r->trial || r->coordinated || r->periodic || r->hybrid) return TEMPO_ERR_STATE;
    uint32_t n = r->plan->n_parts;
    if (c->count > n) return tempo__runtime_fail(r, TEMPO_ERR_CONFIG, "periodic policy: duplicate/extra activations");
    for (uint32_t i=0; i<n; i++) {
        if (!r->parts[i].initialized) return TEMPO_ERR_STATE;
        if (!(r->parts[i].caps.features & TEMPO_FEATURE_REGISTERED_WORK))
            return tempo__runtime_fail(r, TEMPO_ERR_UNSUPPORTED, "periodic policy participant '%s': complete registered work required", r->parts[i].ctx.name);
        if (r->parts[i].adapter.advance)
            return tempo__runtime_fail(r, TEMPO_ERR_UNSUPPORTED, "periodic policy participant '%s': continuous advancement requires a hybrid director", r->parts[i].ctx.name);
    }
    tempo_periodic_state_t *s = calloc(1, sizeof(*s));
    if (!s) return TEMPO_ERR_NO_MEMORY;
    r->periodic = s;
    s->activations = calloc(n, sizeof(*s->activations));
    s->indices = calloc(n, sizeof(*s->indices)); s->next = calloc(n, sizeof(*s->next));
    s->held = calloc(n, 1); s->sample_sources = calloc(n, 1);
    uint32_t inputs = tempo_plan_n_input_slots(r->plan);
    s->sampled_inputs = calloc(inputs ? inputs : 1, 1);
    if (!s->activations || !s->indices || !s->next || !s->held || !s->sampled_inputs || !s->sample_sources)
        return tempo__runtime_fail(r, TEMPO_ERR_NO_MEMORY, "cannot allocate periodic registry");
    for (uint32_t i=0; i<c->count; i++) {
        const tempo_activation_t *a = &c->activations[i];
        tempo_time_t first;
        if (a->participant >= n || tempo_activation_time(a->period, a->phase, 0, &first) < 0)
            return tempo__runtime_fail(r, TEMPO_ERR_CONFIG, "periodic policy activation %u: invalid participant, period or phase", i);
        uint32_t id = a->participant;
        tempo_runtime_part_t *p = &r->parts[id];
        if (s->activations[id].period)
            return tempo__runtime_fail(r, TEMPO_ERR_CONFIG, "periodic policy participant '%s': duplicate activation", p->ctx.name);
        if (!(p->caps.features & TEMPO_FEATURE_PERIODIC))
            return tempo__runtime_fail(r, TEMPO_ERR_UNSUPPORTED, "periodic policy participant '%s': PERIODIC/activate capability required", p->ctx.name);
        if ((p->caps.period && (p->caps.period != a->period || p->caps.phase != a->phase)) ||
            a->period % p->caps.resolution || a->phase % p->caps.resolution)
            return tempo__runtime_fail(r, TEMPO_ERR_CONFIG, "periodic policy participant '%s': period/phase conflicts with adapter timing contract", p->ctx.name);
        s->activations[id] = *a;
    }
    for (uint32_t id=0; id<n; id++) if (!s->activations[id].period &&
        (r->parts[id].caps.period || !(r->parts[id].caps.features & TEMPO_FEATURE_EVENT)))
        return tempo__runtime_fail(r, TEMPO_ERR_CONFIG, "periodic policy participant '%s': required activation is missing", r->parts[id].ctx.name);
    for (uint32_t i=0; i<r->plan->n_routes; i++) {
        const tempo_route_t *route = &r->plan->routes[i];
        tempo_runtime_part_t *destination = &r->parts[route->dst_participant];
        if (r->plan->exchange[i].kind == TEMPO_COMM_SAMPLED) {
            if (route->delay || !s->activations[route->dst_participant].period ||
                !(destination->caps.features & TEMPO_FEATURE_CONSTANT_INPUT))
                return tempo__runtime_fail(r, TEMPO_ERR_UNSUPPORTED,
                    "periodic sampled connection %u to '%s': requires activated constant-hold destination and zero delay; delayed signal history unavailable", i, destination->ctx.name);
            s->held[route->dst_participant] = 1; s->sampled_inputs[route->dst_global] = 1;
            s->sample_sources[route->src_participant] = 1; s->sampled = true;
        } else if (r->plan->exchange[i].kind != TEMPO_COMM_EVENT || !(destination->caps.features & TEMPO_FEATURE_EVENT))
            return tempo__runtime_fail(r, TEMPO_ERR_UNSUPPORTED,
                "periodic connection %u to '%s': exact input requires EVENT capability; no implicit event-to-tick conversion", i, destination->ctx.name);
    }
    for (uint32_t i=0; i<r->queue.n; i++) {
        const tempo_message_t *m = r->queue.items[i].record;
        tempo_runtime_part_t *p = &r->parts[m->destination];
        uint32_t input = r->plan->parts[m->destination].input_base + m->destination_port;
        if (!(p->caps.features & TEMPO_FEATURE_EVENT) || s->sampled_inputs[input])
            return tempo__runtime_fail(r, TEMPO_ERR_UNSUPPORTED, "periodic participant '%s': registered exact input needs EVENT and a separate event port", p->ctx.name);
    }
    return tempo__periodic_reset(r);
}
int tempo__periodic_before(tempo_runtime_t *r, const tempo_message_t *m)
{
    tempo_periodic_state_t *s = r->periodic;
    if (!s) return TEMPO_OK;
    int rc;
    if (s->sampled && !s->initialized) {
        if ((rc = tempo_sample_view_capture(r, &s->view)) < 0) return rc;
        for (uint32_t id=0; id<r->plan->n_parts; id++) if (s->held[id]) {
            tempo_time_t end = s->next[id] < r->cfg.end ? s->next[id] : r->cfg.end;
            if ((rc = tempo__sample_view_hold(r, s->view, id, r->cfg.start, end)) < 0) return rc;
        }
        s->view_time = r->cfg.start; s->initialized = true;
    }
    if (!m) return TEMPO_OK;
    if (s->sampled && s->view_time != m->receive.time) {
        for (uint32_t id=0; id<r->plan->n_parts; id++) if (s->sample_sources[id])
            if ((rc = tempo_sample_view_refresh(s->view, id)) < 0) return rc;
        s->view_time = m->receive.time;
    }
    uint32_t id = m->destination;
    if (m->flags & TEMPO_MESSAGE_ACTIVATION) {
        if (!s->activations[id].period || s->next[id] != m->receive.time || m->receive.microstep)
            return tempo__runtime_fail(r, TEMPO_ERR_STATE, "participant '%s': stale or malformed periodic activation", r->parts[id].ctx.name);
        if (s->held[id]) {
            tempo_time_t next = following(s, id);
            if (next > r->cfg.end) next = r->cfg.end;
            return tempo__sample_view_hold(r, s->view, id, m->receive.time, next);
        }
    } else {
        uint32_t input = r->plan->parts[id].input_base + m->destination_port;
        if (s->sampled_inputs[input])
            return tempo__runtime_fail(r, TEMPO_ERR_UNSUPPORTED,
                "participant '%s': exact event cannot overwrite held sampled input without an explicit conversion", r->parts[id].ctx.name);
    }
    return TEMPO_OK;
}
int tempo__periodic_after(tempo_runtime_t *r, const tempo_message_t *m)
{
    tempo_periodic_state_t *s = r->periodic;
    if (!s || !(m->flags & TEMPO_MESSAGE_ACTIVATION)) return TEMPO_OK;
    uint32_t id = m->destination;
    tempo_time_t next = following(s, id);
    s->next[id] = next < r->cfg.end ? next : TEMPO_TIME_NEVER;
    if (s->next[id] == TEMPO_TIME_NEVER) return TEMPO_OK;
    s->indices[id]++;
    return tempo__runtime_enqueue_activation(r, id, next);
}
