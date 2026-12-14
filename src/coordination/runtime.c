#include "../runtime/runtime_internal.h"

static tempo_bound_t unknown_bound(tempo_runtime_t *r)
{
    return (tempo_bound_t){.epoch = r->epoch, .phase = TEMPO_PRE_EVENT};
}
static tempo_bound_t infinity_bound(tempo_runtime_t *r)
{
    return (tempo_bound_t){.epoch = r->epoch, .known = 1,
        .tag = {TEMPO_TIME_NEVER, 0, 0}, .phase = TEMPO_CLOSED_BOUNDARY};
}
static int compare_bound(const tempo_bound_t *a, const tempo_bound_t *b)
{
    if (a->known != b->known) return a->known ? 1 : -1;
    if (!a->known) return 0;
    int c = tempo_tag_cmp(a->tag, b->tag);
    return c ? c : (int)a->phase - (int)b->phase;
}
static bool lower(tempo_bound_t *target, const tempo_bound_t *candidate)
{
    if (compare_bound(candidate, target) >= 0) return false;
    *target = *candidate; return true;
}
static tempo_bound_t delayed(tempo_runtime_t *r, tempo_bound_t b, tempo_time_t delay)
{
    if (!b.known || b.tag.time == TEMPO_TIME_NEVER) return b;
    tempo_tag_t tag;
    if (tempo_tag_after(b.tag, delay, &tag) < 0) return infinity_bound(r);
    /* Positive delay collapses ALL production microsteps into receive step
     * zero. Closing one production tag cannot close that receive boundary. */
    if (delay && b.tag.microstep != UINT32_MAX) b.phase = TEMPO_PRE_EVENT;
    b.tag = tag; return b;
}
int tempo_runtime_activity_bound(tempo_runtime_t *r, uint32_t id, tempo_bound_t *out)
{
    if (!r || !out || id >= r->plan->n_parts) return TEMPO_ERR_INVALID_ARG;
    tempo_runtime_part_t *p = &r->parts[id];
    if (p->event_child) {
        *out=unknown_bound(r);
        if (!(p->caps.features&TEMPO_FEATURE_REGISTERED_WORK)) return TEMPO_OK;
        const tempo_message_t *pending=tempo_runtime_peek(p->event_child);
        *out=infinity_bound(r);
        if (pending) { out->tag=pending->receive; out->phase=TEMPO_PRE_EVENT; }
        return TEMPO_OK;
    }
    if (p->permanent_finished || (p->caps.features & TEMPO_FEATURE_REGISTERED_WORK)) {
        *out = infinity_bound(r); return TEMPO_OK;
    }
    *out = unknown_bound(r);
    if (p->caps.features & TEMPO_FEATURE_OUTPUT_BOUND) {
        int rc = p->adapter.output_bound(p->self, out);
        if (rc != TEMPO_OK) return tempo__runtime_fail(r, rc, "participant '%s': output bound callback failed", p->ctx.name);
    }
    if (!out->known) {
        /* Ordinary forward execution cannot emit into its own past. This is
         * a minimal open/closed reached-state contract, never infinity. */
        out->known = 1; out->tag = p->clocks.reached.reached;
        out->phase = p->clocks.reached.phase;
    }
    if (tempo_tag_cmp(out->tag, p->clocks.reached.reached) < 0) {
        out->tag = p->clocks.reached.reached; out->phase = TEMPO_PRE_EVENT;
    }
    out->epoch = r->epoch; out->covered_sequence = 0;
    return TEMPO_OK;
}
int tempo_runtime_next_activity(tempo_runtime_t *r, uint32_t id, tempo_tag_t *out)
{
    if (!r || !out || id >= r->plan->n_parts) return TEMPO_ERR_INVALID_ARG;
    tempo_runtime_part_t *p = &r->parts[id];
    *out = tempo_tag(TEMPO_TIME_NEVER, 0);
    if (!(p->caps.features & TEMPO_FEATURE_KNOWN_ACTIVITY)) return TEMPO_OK;
    int rc = p->adapter.next_activity(p->self, out);
    if (rc != TEMPO_OK) return tempo__runtime_fail(r, rc, "participant '%s': next activity callback failed", p->ctx.name);
    if (tempo_tag_cmp(*out, p->clocks.reached.reached) < 0)
        return tempo__runtime_fail(r, TEMPO_ERR_PARTICIPANT, "participant '%s': next activity is in its past", p->ctx.name);
    return TEMPO_OK;
}
static int native_production(void *context, tempo_runtime_t *r, uint32_t id, tempo_bound_t *out)
{
    (void)context; return tempo_runtime_activity_bound(r, id, out);
}
void tempo__runtime_coordination_free(tempo_runtime_t *r)
{
    if (r->channels) {
        for (uint32_t i = 0; i < r->plan->n_routes; i++) tempo_channel_free(r->channels[i]);
        free(r->channels); r->channels = NULL;
    }
    if (r->parts) for (uint32_t i = 0; i < r->plan->n_parts; i++) {
        tempo_stream_free(r->parts[i].stream); r->parts[i].stream = NULL;
    }
    free(r->production_bounds); r->production_bounds = NULL;
    r->coordinated = false;
}
int tempo__runtime_coordination_reset(tempo_runtime_t *r)
{
    r->production_bounds = calloc(r->plan->n_parts, sizeof(*r->production_bounds));
    r->channels = calloc(r->plan->n_routes, sizeof(*r->channels));
    if (!r->production_bounds || (r->plan->n_routes && !r->channels))
        return tempo__runtime_fail(r, TEMPO_ERR_NO_MEMORY, "cannot allocate coordination state");
    for (uint32_t i = 0; i < r->plan->n_parts; i++) {
        tempo_runtime_part_t *p = &r->parts[i];
        p->stream = tempo_stream_new(r->epoch, i, r->cfg.max_pending);
        if (!p->stream) return tempo__runtime_fail(r, TEMPO_ERR_NO_MEMORY, "cannot allocate producer stream");
        /* Initialization effects were already registered before policy setup. */
        for (uint64_t seq = 1; seq <= p->origin_sequence; seq++) {
            int rc = tempo_stream_receive(p->stream, r->epoch, seq);
            if (rc != TEMPO_OK) return tempo__runtime_fail(r, rc, "initial stream coverage failed");
        }
    }
    for (uint32_t i = 0; i < r->plan->n_routes; i++) {
        r->channels[i] = tempo_channel_new(r->parts[r->plan->routes[i].src_participant].stream, i);
        if (!r->channels[i]) return tempo__runtime_fail(r, TEMPO_ERR_NO_MEMORY, "cannot allocate channel");
    }
    r->coordinated = true;
    return tempo_runtime_refresh_bounds(r);
}
int tempo_runtime_enable_coordination(tempo_runtime_t *r, const tempo_bound_provider_t *provider)
{
    if (!r) return TEMPO_ERR_INVALID_ARG;
    if (r->failure) return r->failure;
    if (r->n_event_directors) for (uint32_t i=0;i<r->plan->n_parts;i++) {
        const tempo_runtime_part_t *p=&r->parts[i];
        if (!(p->caps.features&TEMPO_FEATURE_REGISTERED_WORK) || p->adapter.advance)
            return tempo__runtime_fail(r,TEMPO_ERR_UNSUPPORTED,"conservative hierarchy participant '%s': requires complete registered event work; advancing child/external bounds are unavailable",p->ctx.name);
        if ((p->caps.features&TEMPO_FEATURE_EVENT_DIRECTOR) && !p->event_child)
            return tempo__runtime_fail(r,TEMPO_ERR_UNSUPPORTED,"conservative hierarchy '%s': director lacks compiled boundary routes",p->ctx.name);
    }
    if (r->trial) return TEMPO_ERR_STATE;
    if (r->speculation || r->in_callback || r->coordinated || r->periodic || r->hybrid) return TEMPO_ERR_STATE;
    for (uint32_t i = 0; i < r->plan->n_parts; i++) if (!r->parts[i].initialized) return TEMPO_ERR_STATE;
    if (provider) {
        if (provider->abi_version != TEMPO_ABI_V2 || provider->struct_size != sizeof(*provider) || !provider->name || !provider->production)
            return tempo__runtime_fail(r, TEMPO_ERR_UNSUPPORTED, "bound provider ABI/operations invalid");
        r->provider = *provider;
    } else r->provider = (tempo_bound_provider_t){ TEMPO_V2_INIT(tempo_bound_provider_t),
        .name = "native_contracts", .production = native_production };
    return tempo__runtime_coordination_reset(r);
}
int tempo_runtime_refresh_bounds(tempo_runtime_t *r)
{
    if (!r || !r->coordinated || r->in_callback) return TEMPO_ERR_STATE;
    if (r->failure) return r->failure;
    if (r->trial) return TEMPO_ERR_STATE;
    for (uint32_t i = 0; i < r->plan->n_parts; i++) {
        tempo_bound_t *b = &r->production_bounds[i];
        *b = unknown_bound(r);
        int rc = r->provider.production(r->provider.context, r, i, b);
        if (rc != TEMPO_OK) return tempo__runtime_fail(r, rc, "bound provider '%s' failed for '%s'", r->provider.name, r->parts[i].ctx.name);
        if (b->known > 1 || (b->phase != TEMPO_PRE_EVENT && b->phase != TEMPO_CLOSED_BOUNDARY))
            return tempo__runtime_fail(r, TEMPO_ERR_PARTICIPANT, "bound provider '%s': malformed bound for '%s'", r->provider.name, r->parts[i].ctx.name);
        if (!b->known) {
            b->known = 1; b->tag = r->parts[i].clocks.reached.reached;
            b->phase = TEMPO_PRE_EVENT;
        }
    }
    /* A provider cannot hide registered work inside a child director. Routing
     * wrappers are transparent, so this is a production tag, with no delay. */
    for (uint32_t i=0;i<r->plan->n_parts;i++) if (r->parts[i].event_child) {
        const tempo_message_t *pending=tempo_runtime_peek(r->parts[i].event_child);
        if (pending) {
            tempo_bound_t b={.known=1,.tag=pending->receive,.phase=TEMPO_PRE_EVENT};
            lower(&r->production_bounds[i],&b);
        }
    }
    /* Registered pending work can trigger outputs at its own receive tag. */
    for (uint32_t i = 0; i < r->queue.n; i++) {
        const tempo_message_t *m = r->queue.items[i].record;
        tempo_bound_t b = {.known = 1, .tag = m->receive, .phase = TEMPO_PRE_EVENT};
        lower(&r->production_bounds[m->destination], &b);
    }
    for (uint32_t pass = 0; pass < r->plan->n_parts; pass++) {
        bool changed = false;
        for (uint32_t i = 0; i < r->plan->n_routes; i++) {
            const tempo_route_t *route = &r->plan->routes[i];
            tempo_bound_t incoming = delayed(r, r->production_bounds[route->src_participant], route->delay);
            changed |= lower(&r->production_bounds[route->dst_participant], &incoming);
        }
        if (!changed) break;
    }
    for (uint32_t i = 0; i < r->plan->n_routes; i++) {
        const tempo_route_t *route = &r->plan->routes[i];
        tempo_bound_t b = delayed(r, r->production_bounds[route->src_participant], route->delay);
        b.epoch = r->epoch; b.covered_sequence = r->parts[route->src_participant].origin_sequence;
        tempo_bound_t previous = {0};
        if (r->cfg.diagnostic_capacity) tempo_channel_effective(r->channels[i], &previous);
        int rc = tempo_channel_offer(r->channels[i], &b);
        if (rc < 0) return tempo__runtime_fail(r, rc, "provider '%s': %s", r->provider.name, tempo_channel_error(r->channels[i]));
        if (r->cfg.diagnostic_capacity) {
            tempo_bound_t effective;
            tempo_channel_effective(r->channels[i], &effective);
            if (compare_bound(&previous, &effective) || previous.covered_sequence != effective.covered_sequence) {
                tempo_observation_t o = {.kind=TEMPO_OBS_CHANNEL_BOUND, .participant=route->dst_participant,
                    .tag=effective.tag, .instance=effective.covered_sequence, .trial=i,
                    .value=effective.known ? (double)effective.phase : -1};
                tempo_runtime_observe(r, &o);
            }
        }
    }
    return TEMPO_OK;
}
int tempo_runtime_connection_bound(tempo_runtime_t *r, uint32_t connection, tempo_bound_t *out)
{
    if (!r || !out || !r->coordinated || connection >= r->plan->n_routes) return TEMPO_ERR_INVALID_ARG;
    return tempo_channel_effective(r->channels[connection], out);
}
int tempo_runtime_request(tempo_runtime_t *r, uint32_t id, const tempo_time_request_t *req)
{
    if (!r || !req || id >= r->plan->n_parts || !req->request_id) return TEMPO_ERR_INVALID_ARG;
    if (r->failure) return r->failure;
    if (r->trial) return TEMPO_ERR_STATE;
    if (!r->started || !r->coordinated || r->in_callback) return TEMPO_ERR_STATE;
    tempo_runtime_part_t *p = &r->parts[id];
    if (req->request_id < p->clocks.requested.request_id) return TEMPO_COORD_STALE;
    if (req->request_id == p->clocks.requested.request_id)
        return tempo_tag_cmp(req->desired, p->clocks.requested.desired) ? TEMPO_ERR_STATE : TEMPO_COORD_DUPLICATE;
    if (p->grant_pending) return tempo__runtime_fail(r, TEMPO_ERR_STATE, "participant '%s': cannot replace outstanding grant %llu", p->ctx.name, (unsigned long long)p->clocks.granted.request_id);
    if (tempo_tag_cmp(req->desired, p->clocks.reached.reached) < 0 ||
        tempo_tag_cmp(req->desired, tempo_tag(r->cfg.end, 0)) > 0)
        return tempo__runtime_fail(r, TEMPO_ERR_INVALID_ARG, "participant '%s': requested boundary outside forward run interval", p->ctx.name);
    p->clocks.requested = *req; p->request_pending = true;
    tempo_observation_t o = {.kind = TEMPO_OBS_REQUEST, .participant = id, .tag = req->desired, .instance = req->request_id};
    tempo_runtime_observe(r, &o);
    return TEMPO_OK;
}
int tempo_runtime_grant(tempo_runtime_t *r, uint32_t id, tempo_time_grant_t *out)
{
    if (!r || !out || id >= r->plan->n_parts) return TEMPO_ERR_INVALID_ARG;
    if (r->failure) return r->failure;
    if (r->trial) return TEMPO_ERR_STATE;
    if (!r->started || !r->coordinated || r->in_callback) return TEMPO_ERR_STATE;
    tempo_runtime_part_t *p = &r->parts[id];
    if (!p->request_pending || !p->adapter.advance) return TEMPO_ERR_STATE;
    if (p->grant_pending) { *out = p->clocks.granted; return TEMPO_COORD_DUPLICATE; }
    int rc = tempo_runtime_refresh_bounds(r);
    if (rc < 0) return rc;
    tempo_tag_t boundary = p->clocks.requested.desired;
    if (boundary.time >= r->execution_limit) boundary=tempo_tag(r->execution_limit,0);
    tempo_observation_t dependency = {.kind=TEMPO_OBS_GRANT_LIMIT, .participant=id,
        .tag=tempo_tag(r->execution_limit,0), .instance=p->clocks.requested.request_id};
    tempo_runtime_observe(r, &dependency);
    for (uint32_t i = 0; i < r->plan->n_routes; i++) {
        if (r->plan->routes[i].dst_participant != id) continue;
        tempo_bound_t b;
        tempo_channel_effective(r->channels[i], &b);
        dependency.kind=TEMPO_OBS_GRANT_CHANNEL; dependency.tag=b.tag; dependency.trial=i;
        dependency.value=b.known ? (double)b.phase : -1;
        tempo_runtime_observe(r, &dependency);
        if (!b.known) return TEMPO_WAITING;
        if (tempo_tag_cmp(b.tag, boundary) < 0) boundary = b.tag;
    }
    for (uint32_t i = 0; i < r->queue.n; i++) {
        const tempo_message_t *m = r->queue.items[i].record;
        if (m->destination == id) {
            dependency.kind=TEMPO_OBS_GRANT_INPUT; dependency.tag=m->receive;
            dependency.trial=m->instance; dependency.value=0;
            tempo_runtime_observe(r, &dependency);
            if (tempo_tag_cmp(m->receive, boundary) < 0) boundary = m->receive;
        }
    }
    tempo_tag_t activity;
    if ((rc = tempo_runtime_next_activity(r, id, &activity)) < 0) return rc;
    if (activity.time > p->clocks.reached.reached.time && activity.time != TEMPO_TIME_NEVER) {
        dependency.kind=TEMPO_OBS_GRANT_ACTIVITY; dependency.tag=activity;
        dependency.trial=0; dependency.value=0; tempo_runtime_observe(r, &dependency);
        if (tempo_tag_cmp(activity, boundary) < 0) boundary = activity;
    }
    /* Advance evolves physical state; reactions at a later microstep are a
     * separate event operation. Do not invoke arbitrary zero-size steps. */
    boundary.microstep = 0;
    if (boundary.time <= p->clocks.reached.reached.time || p->permanent_finished) return TEMPO_WAITING;
    tempo_boundary_phase_t phase = boundary.time == r->execution_limit ? TEMPO_PRE_EVENT : TEMPO_CLOSED_BOUNDARY;
    for (uint32_t i = 0; i < r->plan->n_routes; i++) {
        if (r->plan->routes[i].dst_participant != id) continue;
        tempo_bound_t b; tempo_channel_effective(r->channels[i], &b);
        if (!tempo_bound_closes(&b, boundary)) phase = TEMPO_PRE_EVENT;
    }
    for (uint32_t i = 0; i < r->queue.n; i++) {
        const tempo_message_t *m = r->queue.items[i].record;
        if (m->destination == id && tempo_tag_cmp(m->receive, boundary) <= 0) phase = TEMPO_PRE_EVENT;
    }
    if (phase == TEMPO_PRE_EVENT && !(p->caps.features & TEMPO_FEATURE_PRE_EVENT))
        return tempo__runtime_fail(r, TEMPO_ERR_UNSUPPORTED, "conservative participant '%s' cannot honor pre-event grant at %llu ns", p->ctx.name, (unsigned long long)boundary.time);
    if (boundary.time % p->caps.resolution ||
        (p->caps.fixed_step && (boundary.time - p->clocks.reached.reached.time) % p->caps.fixed_step))
        return tempo__runtime_fail(r, TEMPO_ERR_UNSUPPORTED, "participant '%s': required event/grant boundary violates resolution or fixed step", p->ctx.name);
    *out = (tempo_time_grant_t){.request_id = p->clocks.requested.request_id, .allowed = boundary, .phase = phase};
    p->clocks.granted = *out; p->grant_pending = true; r->stats.grants++;
    tempo_observation_t o = {.kind = TEMPO_OBS_GRANT, .participant = id, .tag = boundary, .instance = out->request_id, .value=phase};
    tempo_runtime_observe(r, &o);
    return TEMPO_OK;
}
int tempo_runtime_advance(tempo_runtime_t *r, uint32_t id, const tempo_time_grant_t *grant, tempo_step_result_t *out)
{
    if (!r || !grant || !out || id >= r->plan->n_parts) return TEMPO_ERR_INVALID_ARG;
    if (r->failure) return r->failure;
    if (r->trial) return TEMPO_ERR_STATE;
    if (!r->started || !r->coordinated || r->in_callback) return TEMPO_ERR_STATE;
    tempo_runtime_part_t *p = &r->parts[id];
    if (!p->grant_pending || grant->request_id != p->clocks.granted.request_id ||
        tempo_tag_cmp(grant->allowed, p->clocks.granted.allowed) ||
        grant->phase != p->clocks.granted.phase || grant->provisional)
        return tempo__runtime_fail(r, TEMPO_ERR_STATE, "participant '%s': stale or unvalidated grant", p->ctx.name);
    tempo_tag_t before = p->clocks.reached.reached;
    *out = (tempo_step_result_t){.request_id = grant->request_id, .reached = before,
                                .phase = TEMPO_PRE_EVENT, .reason = TEMPO_ERROR};
    r->active = id; r->callback_tag = before; r->cause = 0; r->in_callback = r->advancing = true;
    int rc = p->adapter.advance(p->self, grant, out);
    r->in_callback = r->advancing = false; r->stats.advances++;
    if (rc != TEMPO_OK || r->failure || out->reason == TEMPO_ERROR) {
        tempo__runtime_clear_effects(r);
        return tempo__runtime_fail(r, rc < 0 ? rc : TEMPO_ERR_PARTICIPANT, "participant '%s': advance failed", p->ctx.name);
    }
    if (out->request_id != grant->request_id || out->reason < TEMPO_TARGET_REACHED || out->reason > TEMPO_FINISHED ||
        (out->phase != TEMPO_PRE_EVENT && out->phase != TEMPO_CLOSED_BOUNDARY) ||
        tempo_tag_cmp(out->reached, before) < 0 || tempo_tag_cmp(out->reached, grant->allowed) > 0 ||
        (!tempo_tag_cmp(out->reached, grant->allowed) && out->phase > grant->phase) ||
        out->reached.time % p->caps.resolution ||
        (out->reason == TEMPO_EVENT && tempo_tag_cmp(out->reached, grant->allowed) < 0 &&
         !(p->caps.features & TEMPO_FEATURE_EARLY_RETURN)) ||
        (out->reason == TEMPO_TARGET_REACHED && tempo_tag_cmp(out->reached, grant->allowed))) {
        tempo__runtime_clear_effects(r);
        return tempo__runtime_fail(r, TEMPO_ERR_PARTICIPANT, "participant '%s': advance violated request %llu grant %llu:%u (reached %llu:%u, reason %d, phase %d)", p->ctx.name, (unsigned long long)grant->request_id, (unsigned long long)grant->allowed.time, grant->allowed.microstep, (unsigned long long)out->reached.time, out->reached.microstep, out->reason, out->phase);
    }
    if ((rc = tempo__runtime_validate_outputs(r, id)) < 0) { tempo__runtime_clear_effects(r); return rc; }
    for (uint32_t i = 0; i < r->n_effects; i++) {
        const tempo_message_t *m = r->effects[i];
        tempo_tag_t dst = m->destination == id ? out->reached : r->parts[m->destination].clocks.reached.reached;
        if ((uint64_t)i + 1 > UINT64_MAX - p->origin_sequence) {
            tempo__runtime_clear_effects(r);
            return tempo__runtime_fail(r, TEMPO_ERR_OVERFLOW, "origin sequence exhausted");
        }
        if (m->connection != TEMPO_ID_ANY &&
            tempo_channel_validate(r->channels[m->connection], r->epoch, p->origin_sequence + i + 1, m->receive) < 0) {
            uint32_t connection = m->connection;
            tempo__runtime_clear_effects(r);
            return tempo__runtime_fail(r, TEMPO_ERR_TIME_REGRESSION,
                "participant '%s' connection %u: output violates an irrevocable bound", p->ctx.name, connection);
        }
        if (tempo_tag_cmp(m->production, out->reached) > 0 || tempo_tag_cmp(m->receive, dst) < 0) {
            tempo__runtime_clear_effects(r);
            return tempo__runtime_fail(r, TEMPO_ERR_PARTICIPANT, "participant '%s': effect outside reached boundary or receiver overrun", p->ctx.name);
        }
    }
    bool work = r->n_effects || tempo_tag_cmp(out->reached, before) > 0 || out->reason == TEMPO_FINISHED;
    if ((rc = tempo__runtime_publish_effects(r)) < 0) return rc;
    p->clocks.reached = *out; p->clocks.speculative = p->clocks.committed = out->reached;
    p->permanent_finished = out->reason == TEMPO_FINISHED;
    p->request_pending = p->grant_pending = false;
    if (p->commit_serial == UINT64_MAX) return tempo__runtime_fail(r, TEMPO_ERR_OVERFLOW, "commit counter exhausted");
    p->commit_serial++;
    tempo_observation_t o = {.kind = TEMPO_OBS_REACHED, .participant = id, .tag = out->reached, .instance = out->request_id, .value=out->phase};
    tempo_runtime_observe(r, &o);
    o.kind=TEMPO_OBS_STOP; o.value=out->reason; tempo_runtime_observe(r, &o);
    r->active = TEMPO_ID_ANY;
    return work ? TEMPO_PROGRESSED : TEMPO_WAITING;
}
int tempo__runtime_event_ready(tempo_runtime_t *r, const tempo_message_t *m)
{
    int rc = tempo_runtime_refresh_bounds(r);
    if (rc < 0) return rc;
    uint32_t director; tempo__select_event(r,&director);
    uint32_t destination=director==TEMPO_ID_ANY?m->destination:director;
    if (r->parts[destination].permanent_finished)
        return tempo__runtime_fail(r, TEMPO_ERR_PARTICIPANT, "event %llu targets finished participant '%s'", (unsigned long long)m->instance, r->parts[destination].ctx.name);
    /* Global reference order: discover relevant earlier internal boundaries
     * before publishing an ordered semantic record. No transport timing tie. */
    for (uint32_t i = 0; i < r->plan->n_parts; i++) {
        const tempo_runtime_part_t *p = &r->parts[i];
        if (p->adapter.advance && !p->permanent_finished && p->clocks.reached.reached.time < m->receive.time) return TEMPO_WAITING;
    }
    for (uint32_t i = 0; i < r->plan->n_routes; i++) {
        tempo_bound_t b; tempo_channel_effective(r->channels[i], &b);
        if (!tempo_bound_closes(&b, m->receive)) return TEMPO_WAITING;
    }
    return TEMPO_OK;
}
int tempo_runtime_completion(tempo_runtime_t *r)
{
    if (!r || !r->started) return TEMPO_ERR_STATE;
    if (r->failure) return r->failure;
    if (r->trial) return TEMPO_ERR_STATE;
    if (r->finished) return TEMPO_COMPLETE;
    if (!r->coordinated) return TEMPO_WAITING;
    const tempo_message_t *m = tempo_runtime_peek(r);
    if (m && m->receive.time < r->cfg.end) return TEMPO_WAITING;
    for (uint32_t i = 0; i < r->plan->n_parts; i++) {
        const tempo_runtime_part_t *p = &r->parts[i];
        if (p->grant_pending || (p->adapter.advance && !p->permanent_finished && p->clocks.reached.reached.time < r->cfg.end)) return TEMPO_WAITING;
    }
    return TEMPO_COMPLETE;
}
