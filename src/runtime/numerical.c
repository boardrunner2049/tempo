#include "runtime_internal.h"
#include <math.h>
#include "tempo/composition.h"

struct tempo_sample_view {
    tempo_runtime_t *owner;
    tempo_slot_t *values;
    uint8_t *bytes;
    tempo_sample_provenance_t *provenance;
};
typedef struct { tempo_runtime_t *target; uint64_t instance; } trial_delivery;
struct tempo_trial {
    tempo_runtime_t *owner;
    struct tempo_trial *parent;
    uint64_t id;
    uint32_t effect_base, depth;
    tempo_checkpoint_t **states;
    tempo_time_t start, end;
    uint32_t saved;
    uint8_t *completed;
    trial_delivery *deliveries;
    uint32_t n_deliveries, cap_deliveries;
};

int tempo_sample_view_refresh(tempo_sample_view_t *v, uint32_t id)
{
    if (!v || id >= v->owner->plan->n_parts) return TEMPO_ERR_INVALID_ARG;
    tempo_runtime_t *r = v->owner;
    if (r->in_callback) return TEMPO_ERR_STATE;
    tempo_runtime_part_t *p = &r->parts[id];
    const plan_participant_t *pp = &r->plan->parts[id];
    int rc = tempo__runtime_validate_outputs(r, id);
    if (rc < 0) return rc;
    if (pp->n_outputs) tempo__slots_copy(v->values + pp->output_base, p->outputs, pp->n_outputs);
    for (uint32_t i = 0; i < pp->n_outputs; i++) {
        v->provenance[pp->output_base + i] = (tempo_sample_provenance_t){
            .sample = p->clocks.reached.reached, .generation = p->outputs[i].generation,
            .rule = TEMPO_SAMPLE_CONSTANT, .valid = 1 };
    }
    return TEMPO_OK;
}
int tempo_sample_view_capture(tempo_runtime_t *r, tempo_sample_view_t **out)
{
    if (!r || !out) return TEMPO_ERR_INVALID_ARG;
    *out = NULL;
    if (r->in_callback || r->initializing) return TEMPO_ERR_STATE;
    if (!r->started) for (uint32_t i=0; i<r->plan->n_parts; i++)
        if (!r->parts[i].initialized) return TEMPO_ERR_STATE;
    tempo_sample_view_t *v = calloc(1, sizeof(*v));
    if (!v) return TEMPO_ERR_NO_MEMORY;
    v->owner = r;
    uint32_t n = tempo_plan_n_output_slots(r->plan);
    int rc = tempo__slots_new(r->plan->outputs, n, &v->values, &v->bytes);
    if (rc < 0) { tempo_sample_view_free(v); return rc; }
    v->provenance = calloc(n ? n : 1, sizeof(*v->provenance));
    if (!v->provenance) { tempo_sample_view_free(v); return TEMPO_ERR_NO_MEMORY; }
    for (uint32_t i = 0; i < r->plan->n_parts; i++) {
        rc = tempo_sample_view_refresh(v, i);
        if (rc < 0) { tempo_sample_view_free(v); return rc; }
    }
    *out = v;
    return TEMPO_OK;
}
void tempo_sample_view_free(tempo_sample_view_t *v)
{
    if (!v) return;
    free(v->values); free(v->bytes); free(v->provenance); free(v);
}
int tempo_sample_view_value(const tempo_sample_view_t *v, uint32_t output,
                            tempo_payload_t *value, tempo_sample_provenance_t *provenance)
{
    if (!v || !value || output >= tempo_plan_n_output_slots(v->owner->plan)) return TEMPO_ERR_INVALID_ARG;
    const tempo_slot_t *slot = &v->values[output];
    *value = (tempo_payload_t){ .type = v->owner->plan->outputs[output].type,
        .size = slot->len, .bytes = slot->bytes };
    memcpy(&value->scalar, &slot->scalar, sizeof(value->scalar));
    if (provenance) *provenance = v->provenance[output];
    return TEMPO_OK;
}
int tempo_sample_view_bind(tempo_runtime_t *r, const tempo_sample_view_t *v,
                           uint32_t id, tempo_time_t start, tempo_time_t end)
{
    if (!r || !v || v->owner != r || id >= r->plan->n_parts || start > end || end > r->execution_limit)
        return TEMPO_ERR_INVALID_ARG;
    if (!r->trial || r->in_callback || start != r->trial->start || end != r->trial->end)
        return TEMPO_ERR_STATE;
    return tempo__sample_view_hold(r, v, id, start, end);
}
int tempo__sample_view_hold(tempo_runtime_t *r, const tempo_sample_view_t *v,
                           uint32_t id, tempo_time_t start, tempo_time_t end)
{
    if (!r || !v || v->owner != r || id >= r->plan->n_parts || start > end || end > r->execution_limit)
        return TEMPO_ERR_INVALID_ARG;
    tempo_runtime_part_t *p = &r->parts[id];
    for (uint32_t local = 0; local < p->ctx.n_inputs; local++) {
        uint32_t i = r->plan->input_writer[r->plan->parts[id].input_base + local];
        if (i == TEMPO_ID_ANY || r->plan->exchange[i].kind != TEMPO_COMM_SAMPLED) continue;
        const tempo_route_t *route = &r->plan->routes[i];
        if (!(p->caps.features & TEMPO_FEATURE_CONSTANT_INPUT))
            return tempo__runtime_fail(r, TEMPO_ERR_UNSUPPORTED, "participant '%s': constant input approximation unavailable", p->ctx.name);
        if (route->delay)
            return tempo__runtime_fail(r, TEMPO_ERR_UNSUPPORTED, "sampled connection %u: delayed signal history resolver unavailable", i);
        tempo_slot_t *dst = &p->inputs[local];
        if (dst->generation == UINT64_MAX) return tempo__runtime_fail(r, TEMPO_ERR_OVERFLOW, "sample generation exhausted");
        uint64_t generation = dst->generation + 1;
        tempo__slots_copy(dst, &v->values[route->src_global], 1);
        dst->generation = generation;
        p->provenance[local] = v->provenance[route->src_global];
        p->provenance[local].interval_start = start;
        p->provenance[local].interval_end = end;
    }
    return TEMPO_OK;
}

/* Native callbacks are sequential. Exact dispatch is disabled while an
 * ancestor interval is open. Every delivered candidate is journaled by all
 * source-side enclosing intervals, including nested adaptive trials. */
int tempo__trial_route(tempo_runtime_t *source,tempo_runtime_t *target)
{
    bool active=false,covered=false;
    for (tempo_runtime_t *r=source;r;r=r->composition_parent) if (r->trial) {
        active=true;
        for (tempo_runtime_t *p=target;p;p=p->composition_parent) if (p==r) covered=true;
    }
    if (active && !covered) return TEMPO_ERR_UNSUPPORTED;
    return covered?1:0;
}
static tempo_message_t *find_delivery(const trial_delivery *delivery)
{
    tempo_delivery_queue_t *q=&delivery->target->queue;
    for (uint32_t i=0;i<q->n;i++) {
        tempo_message_t *m=q->items[i].record; if (m->instance==delivery->instance) return m;
    }
    return NULL;
}
int tempo__trial_track_delivery(tempo_runtime_t *source,tempo_runtime_t *target,uint64_t instance)
{
    if (!source->composition_parent && !source->n_event_directors) return TEMPO_OK;
    for (tempo_runtime_t *r=source;r;r=r->composition_parent) for (tempo_trial_t *t=r->trial;t;t=t->parent) {
        if (t->n_deliveries==r->cfg.max_pending) {
            uint32_t kept=0;
            for (uint32_t i=0;i<t->n_deliveries;i++) if (find_delivery(&t->deliveries[i])) t->deliveries[kept++]=t->deliveries[i];
            t->n_deliveries=kept;
            if (kept==r->cfg.max_pending) return tempo__runtime_fail(r,TEMPO_ERR_OVERFLOW,"trial delivery journal limit %u reached",r->cfg.max_pending);
        }
        uint32_t before=t->cap_deliveries;
        uint64_t next_capacity=t->n_deliveries<before?before:(before?(uint64_t)before*2:8);
        if ((next_capacity-before)*sizeof(trial_delivery)>UINT64_MAX-r->stats.state_bytes) return TEMPO_ERR_OVERFLOW;
        int rc=TEMPO_RESERVE(&t->deliveries,&t->cap_deliveries,t->n_deliveries+1,trial_delivery); if (rc<0) return rc;
        r->stats.state_bytes+=(uint64_t)(t->cap_deliveries-before)*sizeof(trial_delivery);
        if (r->stats.state_bytes>r->stats.state_peak) r->stats.state_peak=r->stats.state_bytes;
        t->deliveries[t->n_deliveries++]=(trial_delivery){target,instance};
    }
    return TEMPO_OK;
}
static void commit_deliveries(tempo_trial_t *t)
{
    if (t->parent || t->owner->scope) return;
    for (tempo_runtime_t *r=t->owner->composition_parent;r;r=r->composition_parent) if (r->trial || r->scope) return;
    for (uint32_t i=0;i<t->n_deliveries;i++) {
        tempo_message_t *m=find_delivery(&t->deliveries[i]); if (m) m->flags&=~TEMPO_MESSAGE_PROVISIONAL;
    }
}
static void release_trial(tempo_trial_t *t)
{
    for (uint32_t i = 0; i < t->saved; i++) tempo_checkpoint_release(t->states[i]);
    t->owner->stats.state_bytes-=(uint64_t)t->cap_deliveries*sizeof(trial_delivery);
    free(t->deliveries);
    t->owner->trial = t->parent;
    free(t->states); free(t->completed); free(t);
}
int tempo_trial_begin(tempo_runtime_t *r, tempo_time_t end, tempo_trial_t **out)
{
    if (!r || !out || end > r->execution_limit) return TEMPO_ERR_INVALID_ARG;
    *out = NULL;
    if (!r->started || r->speculation || r->in_callback || r->ingress_dirty || r->coordinated || r->periodic || (!r->trial && r->n_effects)) return TEMPO_ERR_STATE;
    if (r->failure) return r->failure;
    tempo_time_t start = r->plan->n_parts ? r->parts[0].clocks.reached.reached.time : r->cfg.start;
    if (end < start) return TEMPO_ERR_TIME_REGRESSION;
    if (r->trial && (end > r->trial->end || start < r->trial->start)) return TEMPO_ERR_INVALID_ARG;
    if (r->trial && r->trial->depth == 64)
        return tempo__runtime_fail(r, TEMPO_ERR_OVERFLOW, "numerical trial nesting exceeds depth limit 64");
    const tempo_message_t *pending = tempo_runtime_peek(r);
    if (pending && pending->receive.time < end)
        return tempo__runtime_fail(r, TEMPO_ERR_UNSUPPORTED,
            "numerical trial [%llu,%llu]: exact boundary at %llu:%u requires a hybrid director",
            (unsigned long long)start, (unsigned long long)end,
            (unsigned long long)pending->receive.time, pending->receive.microstep);
    for (uint32_t i = 0; i < r->plan->n_parts; i++) {
        tempo_runtime_part_t *p = &r->parts[i];
        if (p->clocks.reached.reached.time != start || p->grant_pending || p->request_pending)
            return tempo__runtime_fail(r, TEMPO_ERR_STATE, "numerical region: participant '%s' is not at a common idle boundary", p->ctx.name);
        if (p->adapter.advance && (end - start) % p->caps.resolution)
            return tempo__runtime_fail(r, TEMPO_ERR_UNSUPPORTED,
                "numerical boundary %llu: participant '%s' cannot honor required resolution %llu",
                (unsigned long long)end, p->ctx.name, (unsigned long long)p->caps.resolution);
        uint64_t required = TEMPO_FEATURE_RESTORE_COMPLETE | TEMPO_FEATURE_STAGED_EFFECTS;
        if ((p->caps.features & required) != required)
            return tempo__runtime_fail(r, TEMPO_ERR_UNSUPPORTED, "numerical trial: participant '%s' requires complete restoration and staged effects", p->ctx.name);
    }
    if (r->next_trial == UINT64_MAX) return TEMPO_ERR_OVERFLOW;
    tempo_trial_t *t = calloc(1, sizeof(*t));
    if (!t) return TEMPO_ERR_NO_MEMORY;
    t->owner = r; t->parent = r->trial; t->effect_base = r->n_effects;
    t->depth = t->parent ? t->parent->depth + 1 : 1;
    t->start = start; t->end = end;
    uint32_t n = r->plan->n_parts;
    t->states = calloc(n ? n : 1, sizeof(*t->states));
    t->completed = calloc(n ? n : 1, 1);
    if (!t->states || !t->completed) { release_trial(t); return TEMPO_ERR_NO_MEMORY; }
    for (uint32_t i = 0; i < n; i++) {
        int rc = tempo_participant_save(r, i, &t->states[i]);
        if (rc < 0) { release_trial(t); return rc; }
        t->saved++;
    }
    r->trial = t; t->id = ++r->next_trial;
    tempo_observation_t o = { .kind = TEMPO_OBS_TRIAL, .participant = TEMPO_ID_ANY,
        .tag = tempo_tag(start, 0), .trial = t->id, .value = (double)(end-start) };
    tempo_runtime_observe(r, &o);
    *out = t;
    return TEMPO_OK;
}
tempo_trial_t *tempo_runtime_trial(tempo_runtime_t *r) { return r ? r->trial : NULL; }
uint64_t tempo__trial_id(const tempo_trial_t *t) { return t ? t->id : 0; }
size_t tempo_trial_effect_count(const tempo_trial_t *t)
{
    if (!t || t->owner->trial!=t) return 0;
    size_t count=t->owner->n_effects-t->effect_base;
    for (uint32_t i=0;i<t->n_deliveries;i++) count+=find_delivery(&t->deliveries[i])!=NULL;
    return count;
}
int tempo_trial_error_estimate(tempo_trial_t *t, double residual)
{
    if (!t || t->owner->trial != t || isnan(residual) || residual < 0) return TEMPO_ERR_INVALID_ARG;
    tempo_runtime_t *r = t->owner;
    r->stats.error_estimates++;
    if (residual > 1) r->stats.error_rejections++;
    tempo_observation_t o = { .kind = TEMPO_OBS_ERROR_ESTIMATE, .participant = TEMPO_ID_ANY,
        .tag = tempo_tag(t->end, 0), .trial = t->id, .value = residual };
    tempo_runtime_observe(r, &o);
    return TEMPO_OK;
}
int tempo_trial_residual(tempo_trial_t *t, uint32_t iteration, double residual)
{
    if (!t || t->owner->trial != t || !iteration || isnan(residual) || residual < 0)
        return TEMPO_ERR_INVALID_ARG;
    tempo_runtime_t *r = t->owner;
    r->stats.iterations++;
    tempo_observation_t o = { .kind = TEMPO_OBS_TRIAL, .participant = TEMPO_ID_ANY,
        .tag = tempo_tag(t->end, 0), .trial = t->id, .instance = iteration, .value = residual };
    tempo_runtime_observe(r, &o);
    return TEMPO_OK;
}
int tempo_trial_rewind(tempo_trial_t *t)
{
    if (!t || t->owner->trial != t || t->owner->in_callback) return TEMPO_ERR_STATE;
    tempo_runtime_t *r = t->owner;
    while (r->n_effects > t->effect_base) free(r->effects[--r->n_effects]);
    for (uint32_t i=0;i<t->n_deliveries;i++)
        free(tempo__dq_remove_instance(&t->deliveries[i].target->queue,t->deliveries[i].instance));
    t->n_deliveries=0;
    int result = TEMPO_OK;
    for (uint32_t i = 0; i < t->saved; i++) {
        int rc = tempo_participant_restore(r, t->states[i]);
        if (rc < 0) result = rc;
    }
    memset(t->completed, 0, t->saved);
    r->stats.rejected_steps++; r->stats.retries++;
    tempo_observation_t o = { .kind = TEMPO_OBS_REJECT, .participant = TEMPO_ID_ANY,
        .tag = tempo_tag(t->start, 0), .trial = t->id };
    tempo_runtime_observe(r, &o);
    return result;
}
int tempo_trial_discard(tempo_trial_t *t)
{
    if (!t || t->owner->trial != t || t->owner->in_callback) return TEMPO_ERR_STATE;
    int rc = tempo_trial_rewind(t);
    release_trial(t);
    return rc;
}
int tempo_trial_advance(tempo_trial_t *t, uint32_t id, tempo_step_result_t *out)
{
    if (!t || !out || id >= t->saved) return TEMPO_ERR_INVALID_ARG;
    tempo_runtime_t *r = t->owner;
    if (r->failure) return r->failure;
    if (r->trial != t || r->in_callback || r->ingress_dirty || t->completed[id] || t->start == t->end) return TEMPO_ERR_STATE;
    tempo_runtime_part_t *p = &r->parts[id];
    if (p->clocks.reached.reached.time != t->start) return TEMPO_ERR_STATE;
    tempo_time_t duration = t->end - t->start;
    if (!p->adapter.advance || !(p->caps.features & TEMPO_FEATURE_PRE_EVENT) || (duration % p->caps.resolution) ||
        (p->caps.fixed_step && duration != p->caps.fixed_step))
        return tempo__runtime_fail(r, TEMPO_ERR_UNSUPPORTED, "numerical trial: participant '%s' cannot honor interval duration", p->ctx.name);
    tempo_time_grant_t grant = { .request_id = t->id, .allowed = tempo_tag(t->end, 0),
        .phase = TEMPO_PRE_EVENT, .provisional = 1 };
    p->clocks.requested = (tempo_time_request_t){ .request_id = grant.request_id, .desired = grant.allowed };
    p->clocks.granted = grant;
    tempo_observation_t request = {.kind=TEMPO_OBS_REQUEST,.participant=id,.tag=grant.allowed,.instance=grant.request_id,.trial=t->id};
    tempo_runtime_observe(r,&request); request.kind=TEMPO_OBS_GRANT; tempo_runtime_observe(r,&request);
    r->active = id; r->callback_tag = p->clocks.reached.reached; r->cause = 0;
    r->in_callback = r->advancing = true;
    *out = (tempo_step_result_t){0};
    int rc = p->adapter.advance(p->self, &grant, out);
    r->in_callback = r->advancing = false; r->active = TEMPO_ID_ANY;
    r->stats.advances++; r->stats.grants++;
    if (rc != TEMPO_OK || r->failure)
        return tempo__runtime_fail(r, rc, "participant '%s': numerical advance failed", p->ctx.name);
    if (out->request_id != grant.request_id || tempo_tag_cmp(out->reached, r->callback_tag) < 0 ||
        tempo_tag_cmp(out->reached, grant.allowed) > 0 || (out->phase != TEMPO_PRE_EVENT && out->phase != TEMPO_CLOSED_BOUNDARY) ||
        (out->reached.time - t->start) % p->caps.resolution ||
        (out->reason != TEMPO_TARGET_REACHED && out->reason != TEMPO_EVENT && out->reason != TEMPO_BLOCKED && out->reason != TEMPO_FINISHED) ||
        (out->reason == TEMPO_TARGET_REACHED && tempo_tag_cmp(out->reached, grant.allowed)) ||
        (!tempo_tag_cmp(out->reached, grant.allowed) && out->phase != grant.phase) ||
        (out->reached.time < t->end && !(p->caps.features & TEMPO_FEATURE_EARLY_RETURN)))
        return tempo__runtime_fail(r, TEMPO_ERR_PARTICIPANT, "participant '%s': malformed numerical advance result", p->ctx.name);
    for (uint32_t i = 0; i < r->n_effects; i++)
        if (r->effects[i]->source == id && tempo_tag_cmp(r->effects[i]->production, out->reached) > 0)
            return tempo__runtime_fail(r, TEMPO_ERR_PARTICIPANT, "participant '%s': effect produced beyond actual reached tag", p->ctx.name);
    rc = tempo__runtime_validate_outputs(r, id);
    if (rc < 0) return rc;
    p->clocks.reached = *out; p->clocks.speculative = out->reached;
    t->completed[id] = (out->reason == TEMPO_TARGET_REACHED || (r->hybrid && out->reason == TEMPO_EVENT)) && out->reached.time == t->end ? 1 : 2;
    p->boundary_ready = TEMPO_TIME_NEVER;
    for (uint32_t i = 0; i < p->ctx.n_outputs; i++) {
        if (p->outputs[i].generation == UINT64_MAX) return TEMPO_ERR_OVERFLOW;
        p->outputs[i].generation++;
    }
    tempo_observation_t o = { .kind = TEMPO_OBS_REACHED, .participant = id,
        .tag = out->reached, .trial = t->id, .instance=out->request_id, .value=out->phase };
    tempo_runtime_observe(r, &o);
    o.kind=TEMPO_OBS_STOP; o.value=out->reason; tempo_runtime_observe(r, &o);
    return TEMPO_OK;
}
int tempo_trial_idle(tempo_trial_t *t, uint32_t id)
{
    if (!t || id >= t->saved) return TEMPO_ERR_INVALID_ARG;
    tempo_runtime_t *r = t->owner;
    if (r->failure) return r->failure;
    if (r->trial != t || r->in_callback || r->ingress_dirty || t->completed[id]) return TEMPO_ERR_STATE;
    tempo_runtime_part_t *p = &r->parts[id];
    if (p->adapter.advance || !(p->caps.features & TEMPO_FEATURE_REGISTERED_WORK))
        return tempo__runtime_fail(r, TEMPO_ERR_UNSUPPORTED, "participant '%s': idle readiness requires complete registered event work and no opaque advance", p->ctx.name);
    p->clocks.reached = (tempo_step_result_t){.request_id=t->id,.reached=tempo_tag(t->end,0),.phase=TEMPO_PRE_EVENT,.reason=TEMPO_TARGET_REACHED};
    p->clocks.speculative = p->clocks.reached.reached;
    t->completed[id] = 1;
    return TEMPO_OK;
}
int tempo_trial_evaluate(tempo_trial_t *t, uint32_t id)
{
    if (!t || id >= t->saved) return TEMPO_ERR_INVALID_ARG;
    tempo_runtime_t *r = t->owner;
    if (r->failure) return r->failure;
    if (r->trial != t || r->in_callback || r->ingress_dirty || t->start != t->end || t->completed[id]) return TEMPO_ERR_STATE;
    tempo_runtime_part_t *p = &r->parts[id];
    if (!(p->caps.features & TEMPO_FEATURE_EVALUATE))
        return tempo__runtime_fail(r, TEMPO_ERR_UNSUPPORTED, "participant '%s': numerical reevaluation unavailable", p->ctx.name);
    r->active = id; r->callback_tag = p->clocks.reached.reached;
    r->in_callback = r->evaluating = true;
    int rc = p->adapter.evaluate(p->self);
    r->in_callback = r->evaluating = false; r->active = TEMPO_ID_ANY;
    if (rc != TEMPO_OK || r->failure) return tempo__runtime_fail(r, rc, "participant '%s': algebraic evaluation failed", p->ctx.name);
    if ((rc = tempo__runtime_validate_outputs(r, id)) < 0) return rc;
    for (uint32_t i = 0; i < p->ctx.n_outputs; i++) {
        if (p->outputs[i].generation == UINT64_MAX) return TEMPO_ERR_OVERFLOW;
        p->outputs[i].generation++;
    }
    t->completed[id] = 1;
    return TEMPO_OK;
}
int tempo_trial_accept(tempo_trial_t *t)
{
    if (!t) return TEMPO_ERR_INVALID_ARG;
    tempo_runtime_t *r = t->owner;
    if (r->failure) return r->failure;
    if (r->trial != t || r->in_callback || r->ingress_dirty) return TEMPO_ERR_STATE;
    for (uint32_t i = 0; i < t->saved; i++) {
        if (t->completed[i] != 1) return tempo__runtime_fail(r, TEMPO_ERR_STATE, "numerical trial: participant '%s' has not completed the interval", r->parts[i].ctx.name);
        if (r->parts[i].commit_serial == UINT64_MAX) return TEMPO_ERR_OVERFLOW;
    }
    const tempo_message_t *tree_pending=tempo_trial_pending_effect(t);
    if (tree_pending && tree_pending->receive.time<t->end)
        return tempo__runtime_fail(r,TEMPO_ERR_UNSUPPORTED,"numerical trial discovered an interior event; hybrid recovery required");
    for (uint32_t i = 0; i < r->n_effects; i++) {
        if (r->effects[i]->receive.time < t->end)
            return tempo__runtime_fail(r, TEMPO_ERR_UNSUPPORTED, "numerical trial discovered an interior event; hybrid boundary recovery required");
    }
    if (t->parent) {
        for (uint32_t i = 0; i < t->saved; i++)
            t->parent->completed[i] = r->parts[i].clocks.reached.reached.time == t->parent->end ? 1 : 0;
        r->stats.provisional_accepts++;
        tempo_observation_t o = { .kind = TEMPO_OBS_PROVISIONAL_ACCEPT, .participant = TEMPO_ID_ANY,
            .tag = tempo_tag(t->end, 0), .trial = t->id };
        tempo_runtime_observe(r, &o);
        release_trial(t);
        return TEMPO_OK;
    }
    /* Reserve the complete batch before publication: no allocation failure
     * may leave a prefix of rejected trial effects in the public queue. */
    if (r->n_effects > r->cfg.max_pending - r->queue.n)
        return tempo__runtime_fail(r, TEMPO_ERR_OVERFLOW, "trial publication exceeds pending limit");
    for (uint32_t id = 0; id < t->saved; id++) {
        uint64_t count = 0;
        for (uint32_t i = 0; i < r->n_effects; i++) count += r->effects[i]->source == id;
        if (count > UINT64_MAX - r->parts[id].origin_sequence)
            return tempo__runtime_fail(r, TEMPO_ERR_OVERFLOW, "trial origin sequence exhausted");
    }
    int reserved = TEMPO_RESERVE(&r->queue.items, &r->queue.cap,
                                 r->queue.n + r->n_effects, tempo_delivery_t);
    if (reserved < 0) return tempo__runtime_fail(r, reserved, "cannot reserve trial publication");
    if (!r->scope) for (uint32_t i = 0; i < r->n_effects; i++) r->effects[i]->flags &= ~TEMPO_MESSAGE_PROVISIONAL;
    int rc = tempo__runtime_publish_effects(r);
    if (rc < 0) return rc;
    commit_deliveries(t);
    for (uint32_t i = 0; i < t->saved; i++) {
        if (!r->scope) r->parts[i].clocks.committed = r->parts[i].clocks.reached.reached;
        r->parts[i].commit_serial++;
    }
    if (r->scope) r->stats.provisional_accepts++; else r->stats.accepted_steps++;
    tempo_observation_t o = { .kind = r->scope ? TEMPO_OBS_PROVISIONAL_ACCEPT : TEMPO_OBS_ACCEPT, .participant = TEMPO_ID_ANY,
        .tag = tempo_tag(t->end, 0), .trial = t->id };
    tempo_runtime_observe(r, &o);
    release_trial(t);
    return TEMPO_OK;
}

struct tempo_effect_view { tempo_message_t **messages; uint32_t count; };
bool tempo__payload_equal(const tempo_payload_t *a, const tempo_payload_t *b)
{
    if (a->type != b->type || a->size != b->size) return false;
    switch (a->type) {
    case TEMPO_TYPE_BOOL: return a->scalar.b == b->scalar.b;
    case TEMPO_TYPE_INT64: return a->scalar.i64 == b->scalar.i64;
    case TEMPO_TYPE_FLOAT32: return !memcmp(&a->scalar.f32,&b->scalar.f32,sizeof(float));
    case TEMPO_TYPE_FLOAT64: return !memcmp(&a->scalar.f64,&b->scalar.f64,sizeof(double));
    case TEMPO_TYPE_BYTES: return !a->size || !memcmp(a->bytes,b->bytes,a->size);
    default: return false;
    }
}
static int effect_compare(const void *a, const void *b)
{
    const tempo_message_t *x=*(tempo_message_t *const *)a,*y=*(tempo_message_t *const *)b;
    return tempo_semantic_key_compare(&x->order,&y->order);
}
const tempo_message_t *tempo_trial_pending_effect(const tempo_trial_t *t)
{
    if (!t || t->owner->trial != t) return NULL;
    const tempo_message_t *least=t->owner->n_event_directors?tempo_runtime_peek(t->owner):NULL;
    for (uint32_t i=t->effect_base;i<t->owner->n_effects;i++) {
        const tempo_message_t *m=t->owner->effects[i];
        if (!least || tempo_semantic_key_compare(&m->order,&least->order)<0) least=m;
    }
    for (uint32_t i=0;i<t->n_deliveries;i++) {
        const tempo_message_t *m=find_delivery(&t->deliveries[i]);
        if (m && (!least || tempo_semantic_key_compare(&m->order,&least->order)<0)) least=m;
    }
    return least;
}
void tempo_effect_view_free(tempo_effect_view_t *v)
{
    if (!v) return;
    for (uint32_t i=0;i<v->count;i++) free(v->messages[i]);
    free(v->messages); free(v);
}
static int capture_message(tempo_effect_view_t *v,uint32_t *capacity,uint32_t limit,const tempo_message_t *m)
{
    for (uint32_t i=0;i<v->count;i++) if (v->messages[i]->instance==m->instance) return TEMPO_OK;
    if (v->count>=limit) return TEMPO_ERR_OVERFLOW;
    int rc=TEMPO_RESERVE(&v->messages,capacity,v->count+1,tempo_message_t *); if (rc<0) return rc;
    tempo_message_t *copy=tempo__message_copy(m); if (!copy) return TEMPO_ERR_NO_MEMORY;
    v->messages[v->count++]=copy; return TEMPO_OK;
}
static int capture_tree_queue(tempo_runtime_t *r,tempo_effect_view_t *v,uint32_t *capacity,uint32_t limit)
{
    for (uint32_t i=0;i<r->queue.n;i++) {
        int rc=capture_message(v,capacity,limit,r->queue.items[i].record); if (rc<0) return rc;
    }
    for (uint32_t i=0;i<r->plan->n_parts;i++) if (r->parts[i].event_child) {
        int rc=capture_tree_queue(r->parts[i].event_child,v,capacity,limit); if (rc<0) return rc;
    }
    return TEMPO_OK;
}
int tempo_trial_effects_capture(const tempo_trial_t *t, tempo_effect_view_t **out)
{
    if (!t || !out || t->owner->trial != t) return TEMPO_ERR_STATE;
    *out=NULL;
    tempo_effect_view_t *v=calloc(1,sizeof(*v));
    if (!v) return TEMPO_ERR_NO_MEMORY;
    uint32_t count=t->owner->n_effects-t->effect_base;
    v->messages=calloc(count ? count : 1,sizeof(*v->messages));
    if (!v->messages) { free(v); return TEMPO_ERR_NO_MEMORY; }
    for (uint32_t i=0;i<count;i++) {
        v->messages[i]=tempo__message_copy(t->owner->effects[t->effect_base+i]);
        if (!v->messages[i]) { tempo_effect_view_free(v); return TEMPO_ERR_NO_MEMORY; }
        v->count++;
    }
    uint32_t capacity=count?count:1;
    for (uint32_t i=0;i<t->n_deliveries;i++) {
        const tempo_message_t *m=find_delivery(&t->deliveries[i]); if (!m) continue;
        int rc=capture_message(v,&capacity,t->owner->cfg.max_pending,m);
        if (rc<0) { tempo_effect_view_free(v); return rc; }
    }
    if (t->owner->n_event_directors) {
        int rc=capture_tree_queue(t->owner,v,&capacity,t->owner->cfg.max_pending);
        if (rc<0) { tempo_effect_view_free(v); return rc; }
    }
    if (v->count>1) qsort(v->messages,v->count,sizeof(*v->messages),effect_compare);
    *out=v; return TEMPO_OK;
}
bool tempo_effect_view_equal(const tempo_effect_view_t *a, const tempo_effect_view_t *b)
{
    if (!a || !b || a->count!=b->count) return false;
    for (uint32_t i=0;i<a->count;i++) {
        const tempo_message_t *x=a->messages[i],*y=b->messages[i];
        if (tempo_semantic_key_compare(&x->order,&y->order) || tempo_tag_cmp(x->production,y->production) ||
            tempo_tag_cmp(x->receive,y->receive) || x->source!=y->source || x->destination!=y->destination ||
            x->source_port!=y->source_port || x->destination_port!=y->destination_port || x->connection!=y->connection ||
            x->cause!=y->cause || ((x->flags^y->flags)&~TEMPO_MESSAGE_PROVISIONAL) || !tempo__payload_equal(&x->value,&y->value)) return false;
    }
    return true;
}

int tempo_runtime_bind_sample(tempo_runtime_t *r,uint32_t id,uint32_t input,
                              const tempo_payload_t *v,const tempo_sample_provenance_t *provenance)
{
    if (!r || !v || !provenance || id>=r->plan->n_parts) return TEMPO_ERR_INVALID_ARG;
    if (r->failure) return r->failure;
    if (!r->started || r->in_callback || r->trial || r->ingress_dirty) return TEMPO_ERR_STATE;
    tempo_runtime_part_t *p=&r->parts[id];
    if (input>=p->ctx.n_inputs) return TEMPO_ERR_INVALID_ARG;
    const tempo_port_desc_t *d=&p->ctx.input_desc[input];
    if (p->event_child) for (uint32_t i=0;i<p->n_event_inputs;i++)
        if (p->event_inputs[i].parent_port==input &&
            (!p->event_input_kinds || p->event_input_kinds[i]!=TEMPO_COMM_SAMPLED))
            return tempo__runtime_fail(r,TEMPO_ERR_UNSUPPORTED,"sample cannot enter exact composite boundary '%s' input %u",p->ctx.name,input);
    if (!(p->caps.features&TEMPO_FEATURE_CONSTANT_INPUT) || !provenance->valid ||
        provenance->rule!=TEMPO_SAMPLE_CONSTANT) return TEMPO_ERR_UNSUPPORTED;
    if (r->plan->input_writer[d->global_index]!=TEMPO_ID_ANY)
        return tempo__runtime_fail(r,TEMPO_ERR_CONFIG,"boundary input '%s.%s' already has a compiled writer",p->ctx.name,d->name);
    if (provenance->interval_start!=p->clocks.reached.reached.time ||
        provenance->interval_end<provenance->interval_start || provenance->interval_end>r->execution_limit ||
        provenance->sample.time==TEMPO_TIME_NEVER) return TEMPO_ERR_INVALID_ARG;
    if (v->type!=d->type) return TEMPO_ERR_TYPE_MISMATCH;
    if (v->type==TEMPO_TYPE_BYTES) {
        if (v->size>d->max_bytes || v->size>r->cfg.max_payload || (v->size && !v->bytes)) return TEMPO_ERR_OVERFLOW;
    } else if (v->size || v->bytes || (v->type==TEMPO_TYPE_FLOAT64 && !isfinite(v->scalar.f64)) ||
        (v->type==TEMPO_TYPE_FLOAT32 && !isfinite(v->scalar.f32))) return TEMPO_ERR_PARTICIPANT;
    tempo_slot_t *slot=&p->inputs[input];
    if (slot->generation==UINT64_MAX) return TEMPO_ERR_OVERFLOW;
    slot->generation++; slot->len=v->size; memcpy(&slot->scalar,&v->scalar,sizeof(slot->scalar));
    if (v->size) memcpy(slot->bytes,v->bytes,v->size);
    p->provenance[input]=*provenance; return TEMPO_OK;
}
