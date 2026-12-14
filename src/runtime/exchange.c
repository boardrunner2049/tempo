#include "runtime_internal.h"
#include <math.h>
#include <stdatomic.h>
#include "tempo/composition.h"

static int payload_valid(tempo_runtime_t *r, const tempo_port_desc_t *d, const tempo_payload_t *v)
{
    if (!v || v->type != d->type)
        return tempo__runtime_fail(r, TEMPO_ERR_TYPE_MISMATCH, "participant '%s' port '%s': payload type mismatch", r->plan->parts[d->participant_id].name, d->name);
    if (v->type == TEMPO_TYPE_BYTES) {
        if (v->size > d->max_bytes || v->size > r->cfg.max_payload || (v->size && !v->bytes))
            return tempo__runtime_fail(r, TEMPO_ERR_OVERFLOW, "participant '%s' port '%s': payload exceeds limit or has missing bytes", r->plan->parts[d->participant_id].name, d->name);
    } else if (v->size || v->bytes ||
               (v->type == TEMPO_TYPE_FLOAT64 && !isfinite(v->scalar.f64)) ||
               (v->type == TEMPO_TYPE_FLOAT32 && !isfinite(v->scalar.f32)))
        return tempo__runtime_fail(r, TEMPO_ERR_PARTICIPANT, "participant '%s' port '%s': malformed/nonfinite scalar payload", r->plan->parts[d->participant_id].name, d->name);
    return TEMPO_OK;
}

tempo_message_t *tempo__message_copy(const tempo_message_t *m)
{
    tempo_message_t *copy = malloc(sizeof(*copy) + m->value.size);
    if (!copy) return NULL;
    *copy = *m;
    copy->value.bytes = NULL;
    if (m->value.size) {
        copy->value.bytes = (const uint8_t *)(copy + 1);
        memcpy((void *)copy->value.bytes, m->value.bytes, m->value.size);
    }
    return copy;
}

/* Single-process instance namespace shared by independent/nested runtimes.
 * Semantic order remains based on configured identities, never this counter. */
static _Atomic uint64_t next_instance=1;
int tempo__next_instance(tempo_runtime_t *r,uint64_t *out)
{
    uint64_t value=atomic_load_explicit(&next_instance,memory_order_relaxed);
    do {
        if (value==UINT64_MAX) return tempo__runtime_fail(r,TEMPO_ERR_OVERFLOW,"transmission instance space exhausted");
    } while (!atomic_compare_exchange_weak_explicit(&next_instance,&value,value+1,memory_order_relaxed,memory_order_relaxed));
    *out=value; return TEMPO_OK;
}
static int identity(tempo_runtime_t *r, tempo_message_t *m, uint32_t source)
{
    int rc=tempo__next_instance(r,&m->instance); if (rc<0) return rc;
    m->epoch = r->epoch;
    if (r->trial || r->scope) { m->trial = r->trial ? tempo__trial_id(r->trial) : tempo__scope_id(r->scope); m->flags |= TEMPO_MESSAGE_PROVISIONAL; }
    if (r->executing) { m->trial=tempo__execution_serial(r->executing); m->flags|=TEMPO_MESSAGE_PROVISIONAL; }
    m->source = source;
    m->cause = r->in_callback ? r->cause : 0;
    if (source == TEMPO_ID_ANY) {
        if (r->external_sequence == UINT64_MAX) return tempo__runtime_fail(r, TEMPO_ERR_OVERFLOW, "external logical emission overflow");
        m->order.source = TEMPO_ID_ANY;
        m->order.emission = r->external_sequence++;
    } else {
        if (r->parts[source].emission == UINT64_MAX) return tempo__runtime_fail(r, TEMPO_ERR_OVERFLOW, "participant '%s': logical emission overflow", r->parts[source].ctx.name);
        m->order.source = r->parts[source].stable_id;
        m->order.emission = r->parts[source].emission++;
    }
    return TEMPO_OK;
}

int tempo__runtime_enqueue(tempo_runtime_t *r, tempo_message_t *m)
{
    tempo_delivery_t d = {0};
    if (m->destination>=r->plan->n_parts) return TEMPO_ERR_INVALID_ARG;
    tempo_runtime_part_t *destination=&r->parts[m->destination];
    if (destination->event_child) {
        for (uint32_t i=0;i<destination->n_event_inputs;i++) {
            const tempo_boundary_map_t *map=&destination->event_inputs[i];
            if (map->parent_port!=m->destination_port) continue;
            if (destination->event_input_kinds && destination->event_input_kinds[i]!=TEMPO_COMM_EVENT)
                return tempo__runtime_fail(r,TEMPO_ERR_UNSUPPORTED,"exact event cannot enter sampled composite boundary");
            tempo_runtime_t *child=destination->event_child;
            m->destination=map->child_participant; m->destination_port=map->child_port;
            m->order.destination=child->parts[m->destination].stable_id; m->order.port=m->destination_port;
            m->flags|=TEMPO_MESSAGE_ROUTED;
            return tempo__runtime_enqueue(child,m);
        }
        return tempo__runtime_fail(r,TEMPO_ERR_CONFIG,"event composite input has no boundary mapping");
    }
    if (r->queue.n >= r->cfg.max_pending)
        return tempo__runtime_fail(r, TEMPO_ERR_OVERFLOW, "pending event limit %u exceeded at %llu:%u", r->cfg.max_pending, (unsigned long long)m->receive.time, m->receive.microstep);
    d.time = m->receive.time; d._pad = m->receive.microstep;
    d.route = m->order.source; d.seq = m->order.emission; d.record = m;
    int rc = tempo__dq_push(&r->queue, &d, NULL, 0);
    if (rc < 0) return tempo__runtime_fail(r, rc, "cannot allocate event queue");
    if (r->queue.n > r->stats.pending_peak) r->stats.pending_peak = r->queue.n;
    return TEMPO_OK;
}
static int stage_to(tempo_runtime_t *r, const tempo_message_t *message, tempo_runtime_t *target, tempo_runtime_t *connection_owner)
{
    tempo_message_t *m;
    if(r->callback_result) return tempo__runtime_fail(r,TEMPO_ERR_STATE,"participant '%s': effect after terminal model report",r->parts[r->active].ctx.name);
    int transaction=tempo__trial_route(r,target);
    if (transaction<0) return tempo__runtime_fail(r,transaction,
        "interval export from '%s' to '%s' lacks a common restorable director",
        r->parts[message->source].ctx.name,target->parts[message->destination].ctx.name);
    if (!transaction && r->event_route_offsets && !!r->scope!=!!target->scope)
        return tempo__runtime_fail(r,TEMPO_ERR_UNSUPPORTED,"event route from '%s' to '%s' crosses an unsupported provisional boundary",
            r->parts[message->source].ctx.name,target->parts[message->destination].ctx.name);
    if (r->n_effects >= r->cfg.max_pending || r->queue.n > r->cfg.max_pending - r->n_effects - 1)
        return tempo__runtime_fail(r, TEMPO_ERR_OVERFLOW, "pending effects exceed event limit");
    int rc = TEMPO_RESERVE(&r->effects, &r->cap_effects, r->n_effects + 1, tempo_message_t *);
    if (rc < 0 || !(m = tempo__message_copy(message))) return tempo__runtime_fail(r, TEMPO_ERR_NO_MEMORY, "cannot copy staged event");
    if (r->event_route_offsets) {
        rc=TEMPO_RESERVE(&r->effect_targets,&r->cap_effect_targets,r->n_effects+1,tempo_runtime_t *);
        if (rc<0) { free(m); return tempo__runtime_fail(r,rc,"cannot retain event target"); }
        rc=TEMPO_RESERVE(&r->effect_connection_owners,&r->cap_effect_connection_owners,r->n_effects+1,tempo_runtime_t *);
        if (rc<0) { free(m); return tempo__runtime_fail(r,rc,"cannot retain modeled connection owner"); }
        r->effect_targets[r->n_effects]=target;
        r->effect_connection_owners[r->n_effects]=connection_owner;
    }
    r->effects[r->n_effects++] = m;
    return TEMPO_OK;
}
static int stage(tempo_runtime_t *r,const tempo_message_t *m) { return stage_to(r,m,r,r); }
int tempo__runtime_publish_effects(tempo_runtime_t *r)
{
    if (r->executing) return tempo__speculation_capture(r);
    for (uint32_t i = 0; i < r->n_effects; i++) {
        tempo_message_t *m = r->effects[i];
        tempo_runtime_part_t *source = &r->parts[m->source];
        int rc = TEMPO_OK;
        tempo_runtime_t *authority=r->event_route_offsets?r->effect_connection_owners[i]:r;
        tempo_runtime_part_t *channel_source=NULL;
        uint64_t coverage=0;
        if (authority->coordinated && m->connection!=TEMPO_ID_ANY) {
            channel_source=&authority->parts[authority->plan->routes[m->connection].src_participant];
            if (channel_source->origin_sequence==UINT64_MAX) rc=TEMPO_ERR_OVERFLOW;
            else {
                coverage=channel_source->origin_sequence+1;
                rc=tempo_channel_validate(authority->channels[m->connection],authority->epoch,coverage,m->receive);
            }
            if (rc<0) rc=tempo__runtime_fail(r,rc,"participant '%s' connection %u: routed effect %llu violates an irrevocable bound",source->ctx.name,m->connection,(unsigned long long)m->instance);
        }
        if (rc==TEMPO_OK) {
            if (source->origin_sequence==UINT64_MAX)
                rc=tempo__runtime_fail(r,TEMPO_ERR_OVERFLOW,"origin sequence exhausted");
            else m->origin_sequence=++source->origin_sequence;
        }
        bool registered = false;
        if (rc == TEMPO_OK) {
            tempo_runtime_t *target=r->event_route_offsets ? r->effect_targets[i] : r;
            rc=tempo__trial_track_delivery(r,target,m->instance);
            if (rc==TEMPO_OK) rc=tempo__runtime_enqueue(target,m);
            registered = rc == TEMPO_OK;
        }
        if (rc==TEMPO_OK && channel_source && channel_source!=source) {
            channel_source->origin_sequence=coverage;
            rc=tempo_stream_receive(channel_source->stream,authority->epoch,coverage);
            if (rc!=TEMPO_OK) rc=tempo__runtime_fail(r,TEMPO_ERR_STATE,"composite export coverage failed after registration");
        }
        if (rc == TEMPO_OK && source->stream) {
            rc = tempo_stream_receive(source->stream, r->epoch, m->origin_sequence);
            if (rc != TEMPO_OK) rc = tempo__runtime_fail(r, TEMPO_ERR_STATE, "origin coverage accounting failed after registration");
        }
        if (rc < 0) {
            for (uint32_t j = i + (registered ? 1 : 0); j < r->n_effects; j++) free(r->effects[j]);
            r->n_effects = 0;
            return rc;
        }
    }
    r->n_effects = 0;
    return TEMPO_OK;
}

static tempo_runtime_t *callback_runtime(const tempo_adapter_context_t *ctx)
{
    if (!ctx || ctx->abi_version != TEMPO_ABI_V2 || ctx->struct_size != sizeof(*ctx)) return NULL;
    tempo_runtime_t *r = ctx->host;
    if (!r || !r->in_callback || r->active != ctx->participant_id ||
        r->active >= r->plan->n_parts || ctx != &r->parts[r->active].ctx) return NULL;
    return r;
}

static int runtime_emit(const tempo_adapter_context_t *ctx, uint32_t output,
               tempo_tag_t production, const tempo_payload_t *value)
{
    tempo_runtime_t *r = callback_runtime(ctx);
    tempo_port_desc_t port;
    if (!r) return TEMPO_ERR_STATE;
    if (r->failure) return r->failure;
    if (r->initializing) {
        r->initial_output_emitted=true;
        if (r->n_event_directors) return tempo__runtime_fail(r,TEMPO_ERR_UNSUPPORTED,
            "event hierarchy initialization must register autonomous events instead of emitting outputs");
    }
    if (r->callback_result) return tempo__runtime_fail(r,TEMPO_ERR_STATE,"participant '%s': emission after terminal model report",ctx->name);
    if (r->evaluating) return tempo__runtime_fail(r, TEMPO_ERR_PARTICIPANT, "algebraic evaluation cannot emit events or timers");
    if (tempo_plan_local_port(r->plan, r->active, TEMPO_PORT_OUTPUT, output, &port) < 0)
        return tempo__runtime_fail(r, TEMPO_ERR_INVALID_ARG, "participant '%s': invalid emission output %u", ctx->name, output);
    if ((!r->advancing && tempo_tag_cmp(production, r->callback_tag) != 0) ||
        (r->advancing && (tempo_tag_cmp(production, r->callback_tag) < 0 ||
                         tempo_tag_cmp(production, r->parts[r->active].clocks.granted.allowed) > 0)))
        return tempo__runtime_fail(r, TEMPO_ERR_PARTICIPANT, "participant '%s': event production lies outside the authorized callback interval", ctx->name);
    int rc = payload_valid(r, &port, value);
    if (rc < 0) return rc;
    tempo_message_t m = { .source_port = output, .production = production, .value = *value };
    rc = identity(r, &m, r->active);
    if (rc < 0) return rc;
    if (r->event_route_offsets) {
        uint32_t begin=r->event_route_offsets[port.global_index],end=r->event_route_offsets[port.global_index+1];
        for (uint32_t k=begin;k<end;k++) {
            const tempo_event_route_t *route=&r->event_routes[k];
            if ((rc=tempo_tag_after(production,route->delay,&m.receive))<0)
                return tempo__runtime_fail(r,rc,"event hierarchy receive tag overflow");
            m.destination=route->destination; m.destination_port=route->input;
            m.connection=route->connection; m.order.tag=m.receive; m.order.port=route->input;
            m.order.destination=route->target->parts[m.destination].stable_id;
            m.flags|=TEMPO_MESSAGE_ROUTED;
            if (k!=begin && (rc=tempo__next_instance(r,&m.instance))<0) return rc;
            if ((rc=stage_to(r,&m,route->target,route->connection_owner))<0) return rc;
        }
        return TEMPO_OK;
    }
    const tempo_plan_t *plan = r->plan;
    for (uint32_t k = plan->out_route_off[port.global_index]; k < plan->out_route_off[port.global_index + 1]; k++) {
        uint32_t i = plan->out_route_idx[k];
        const tempo_route_t *route = &plan->routes[i];
        if (plan->exchange[i].kind != TEMPO_COMM_EVENT)
            return tempo__runtime_fail(r, TEMPO_ERR_UNSUPPORTED, "participant '%s' output '%s': exact emission on non-event connection %u", ctx->name, port.name, i);
        if ((rc = tempo_tag_after(production, route->delay, &m.receive)) < 0)
            return tempo__runtime_fail(r, rc, "connection %u: receive tag overflow", i);
        m.destination = route->dst_participant;
        m.destination_port = plan->inputs[route->dst_global].local_index;
        m.connection = i; m.order.tag = m.receive; m.order.port = m.destination_port;
        m.order.destination = r->parts[m.destination].stable_id;
        /* Each transmission has a distinct identity, even multicast copies. */
        if (k != plan->out_route_off[port.global_index]) {
            if ((rc=tempo__next_instance(r,&m.instance))<0) return rc;
        }
        if ((rc = stage(r, &m)) < 0) return rc;
    }
    return TEMPO_OK;
}
static int runtime_schedule_at(const tempo_adapter_context_t *ctx, uint32_t input,
                       tempo_tag_t production, tempo_tag_t receive, const tempo_payload_t *value)
{
    tempo_runtime_t *r = callback_runtime(ctx);
    tempo_port_desc_t port;
    if (!r) return TEMPO_ERR_STATE;
    if (r->failure) return r->failure;
    if (r->callback_result) return tempo__runtime_fail(r,TEMPO_ERR_STATE,"participant '%s': emission after terminal model report",ctx->name);
    if (r->evaluating) return tempo__runtime_fail(r, TEMPO_ERR_PARTICIPANT, "algebraic evaluation cannot emit events or timers");
    if (tempo_plan_local_port(r->plan, r->active, TEMPO_PORT_INPUT, input, &port) < 0)
        return tempo__runtime_fail(r, TEMPO_ERR_INVALID_ARG, "participant '%s': invalid timer input %u", ctx->name, input);
    if ((!r->advancing && tempo_tag_cmp(production, r->callback_tag)) ||
        (r->advancing && (tempo_tag_cmp(production, r->callback_tag) < 0 ||
                         tempo_tag_cmp(production, r->parts[r->active].clocks.granted.allowed) > 0)))
        return tempo__runtime_fail(r, TEMPO_ERR_PARTICIPANT, "participant '%s': timer production outside authorized callback interval", ctx->name);
    if (receive.time == TEMPO_TIME_NEVER || tempo_tag_cmp(receive, production) < (r->initializing ? 0 : 1))
        return tempo__runtime_fail(r, TEMPO_ERR_TIME_REGRESSION, "participant '%s': timer must follow its production tag", ctx->name);
    int rc = payload_valid(r, &port, value);
    if (rc < 0) return rc;
    tempo_message_t m = { .source_port = TEMPO_ID_ANY, .destination = r->active,
        .destination_port = input, .connection = TEMPO_ID_ANY, .production = production,
        .receive = receive, .value = *value, .flags = TEMPO_MESSAGE_TIMER };
    if ((rc = identity(r, &m, r->active)) < 0) return rc;
    m.order.tag = receive; m.order.port = input; m.order.destination = r->parts[r->active].stable_id;
    return stage(r, &m);
}
static int runtime_schedule(const tempo_adapter_context_t *ctx,uint32_t input,
                            const tempo_tag_t *production,tempo_tag_t receive,const tempo_payload_t *value)
{
    tempo_runtime_t *r=callback_runtime(ctx);
    if (!r) return TEMPO_ERR_STATE;
    return runtime_schedule_at(ctx,input,production?*production:r->callback_tag,receive,value);
}
void tempo__runtime_host_init(tempo_runtime_t *r)
{
    r->host=(tempo_adapter_host_t){.emit=runtime_emit,.schedule=runtime_schedule,.result=tempo__result_report};
}
int tempo_runtime_inject(tempo_runtime_t *r, uint32_t destination, uint32_t input,
                         tempo_tag_t receive, const tempo_payload_t *value)
{
    tempo_port_desc_t port;
    if (!r) return TEMPO_ERR_INVALID_ARG;
    if (r->failure) return r->failure;
    if (r->started || r->initializing || r->in_callback) return TEMPO_ERR_STATE;
    if (tempo_plan_local_port(r->plan, destination, TEMPO_PORT_INPUT, input, &port) < 0)
        return tempo__runtime_fail(r, TEMPO_ERR_INVALID_ARG, "invalid ingress destination %u port %u", destination, input);
    if (receive.time < r->cfg.start || receive.time == TEMPO_TIME_NEVER)
        return tempo__runtime_fail(r, TEMPO_ERR_INVALID_ARG, "ingress tag outside valid time domain");
    int rc = payload_valid(r, &port, value);
    if (rc < 0) return rc;
    tempo_message_t m = { .source_port = TEMPO_ID_ANY, .destination = destination,
        .destination_port = input, .connection = TEMPO_ID_ANY,
        .production = receive, .receive = receive, .value = *value };
    if ((rc = identity(r, &m, TEMPO_ID_ANY)) < 0) return rc;
    m.order.tag = receive; m.order.port = input; m.order.destination = r->parts[destination].stable_id;
    m.origin_sequence = m.order.emission + 1;
    rc = TEMPO_RESERVE(&r->seeds, &r->cap_seeds, r->n_seeds + 1, tempo_message_t *);
    if (rc < 0) return tempo__runtime_fail(r, rc, "cannot retain external ingress");
    tempo_message_t *seed = tempo__message_copy(&m), *pending = tempo__message_copy(&m);
    if (!seed || !pending) { free(seed); free(pending); return tempo__runtime_fail(r, TEMPO_ERR_NO_MEMORY, "cannot copy ingress"); }
    if ((rc = tempo__runtime_enqueue(r, pending)) < 0) { free(seed); free(pending); return rc; }
    r->seeds[r->n_seeds++] = seed;
    return TEMPO_OK;
}
int tempo__runtime_enqueue_activation(tempo_runtime_t *r, uint32_t id, tempo_time_t time)
{
    tempo_message_t message = { .source_port = TEMPO_ID_ANY, .destination = id,
        .destination_port = TEMPO_ID_ANY, .connection = TEMPO_ID_ANY,
        .production = tempo_tag(time, 0), .receive = tempo_tag(time, 0),
        .flags = TEMPO_MESSAGE_TIMER | TEMPO_MESSAGE_ACTIVATION };
    int rc = identity(r, &message, id);
    if (rc < 0) return rc;
    if (r->parts[id].origin_sequence == UINT64_MAX)
        return tempo__runtime_fail(r, TEMPO_ERR_OVERFLOW, "periodic origin sequence exhausted");
    message.origin_sequence = ++r->parts[id].origin_sequence;
    message.order.tag = message.receive; message.order.port = TEMPO_ID_ANY;
    message.order.destination = r->parts[id].stable_id;
    tempo_message_t *copy = tempo__message_copy(&message);
    if (!copy) return tempo__runtime_fail(r, TEMPO_ERR_NO_MEMORY, "cannot allocate activation");
    rc = tempo__runtime_enqueue(r, copy);
    if (rc < 0) free(copy);
    return rc;
}
const tempo_message_t *tempo__select_event(const tempo_runtime_t *r,uint32_t *director)
{
    *director=TEMPO_ID_ANY;
    if (!r) return NULL;
    const tempo_delivery_t *d=tempo__dq_peek(&r->queue);
    const tempo_message_t *least=d?d->record:NULL;
    if (r->n_event_directors) for (uint32_t i=0;i<r->plan->n_parts;i++) {
        const tempo_runtime_part_t *p=&r->parts[i];
        if (!(p->caps.features&TEMPO_FEATURE_EVENT_DIRECTOR)) continue;
        const tempo_message_t *candidate=p->adapter.peek_event(p->self);
        if (candidate && (!least || tempo_semantic_key_compare(&candidate->order,&least->order)<0)) {
            least=candidate; *director=i;
        }
    }
    return least;
}
const tempo_message_t *tempo_runtime_peek(const tempo_runtime_t *r)
{
    uint32_t director; return tempo__select_event(r,&director);
}
static int dispatch_director(tempo_runtime_t *r,uint32_t id)
{
    tempo_runtime_part_t *p=&r->parts[id];
    if (r->periodic)
        return tempo__runtime_fail(r,TEMPO_ERR_UNSUPPORTED,"event director dispatch requires the local registered-event profile");
    if (p->event_child && !!r->scope!=!!p->event_child->scope)
        return tempo__runtime_fail(r,TEMPO_ERR_STATE,"event director '%s': event tree requires a common enclosing scope",p->ctx.name);
    if (r->n_committed==UINT32_MAX || p->commit_serial==UINT64_MAX) return TEMPO_ERR_OVERFLOW;
    int rc=TEMPO_RESERVE(&r->committed,&r->cap_committed,r->n_committed+1,tempo_message_t *);
    if (rc<0) return rc;
    const tempo_message_t *selected=p->adapter.peek_event(p->self);
    if (!selected) return TEMPO_ERR_STATE;
    tempo_message_t *copy=tempo__message_copy(selected); if (!copy) return TEMPO_ERR_NO_MEMORY;
    const tempo_message_t *completed=NULL;
    r->in_callback=true;
    rc=p->adapter.progress_event(p->self,&completed);
    r->in_callback=false;
    if (rc<0) { free(copy); return tempo__runtime_fail(r,rc,"event director '%s' failed",p->ctx.name); }
    if (rc!=TEMPO_PROGRESSED || !completed || completed->instance!=copy->instance || completed->cause!=copy->cause ||
        tempo_tag_cmp(completed->production,copy->production) || tempo_tag_cmp(completed->receive,copy->receive) ||
        tempo_semantic_key_compare(&completed->order,&copy->order) || !tempo__payload_equal(&completed->value,&copy->value)) {
        free(copy); return tempo__runtime_fail(r,TEMPO_ERR_STATE,"event director '%s' failed to complete its selected leaf reaction",p->ctx.name);
    }
    if ((rc=tempo__runtime_validate_outputs(r,id))<0) { free(copy); return rc; }
    for (uint32_t i=0;i<p->ctx.n_outputs;i++) {
        if (p->outputs[i].generation==UINT64_MAX) { free(copy); return TEMPO_ERR_OVERFLOW; }
        p->outputs[i].generation++;
    }
    if (r->hybrid) for (uint32_t i=0;i<r->plan->n_parts;i++) r->parts[i].boundary_ready=TEMPO_TIME_NEVER;
    copy->flags|=TEMPO_MESSAGE_ROUTED;
    if (r->scope) { copy->flags|=TEMPO_MESSAGE_PROVISIONAL; copy->trial=tempo__scope_id(r->scope); }
    r->committed[r->n_committed++]=copy;
    if (!r->has_semantic_key || tempo_semantic_key_compare(&copy->order,&r->latest_semantic_key)>0) r->latest_semantic_key=copy->order;
    r->has_semantic_key=true;
    if (r->latest_reaction==TEMPO_TIME_NEVER || copy->receive.time>r->latest_reaction) r->latest_reaction=copy->receive.time;
    p->clocks.reached.reached=p->clocks.speculative=copy->receive;
    if (!r->scope) p->clocks.committed=copy->receive;
    p->clocks.reached.reason=TEMPO_EVENT; p->clocks.reached.phase=TEMPO_CLOSED_BOUNDARY;
    p->commit_serial++; r->stats.events++; if (!r->scope) r->stats.committed++;
    tempo_observation_t observation={.kind=TEMPO_OBS_EVENT,.participant=id,.tag=copy->receive,.instance=copy->instance,.trial=r->scope?tempo__scope_id(r->scope):0};
    tempo_runtime_observe(r,&observation); return TEMPO_PROGRESSED;
}

int tempo_runtime_dispatch(tempo_runtime_t *r)
{
    tempo_delivery_t d;
    const tempo_message_t *peek;
    int rc;
    if (!r) return TEMPO_ERR_INVALID_ARG;
    if (r->failure) return r->failure;
    if (!r->started || r->in_callback || r->trial || r->speculation) return TEMPO_ERR_STATE;
    for (tempo_runtime_t *parent=r->composition_parent;parent;parent=parent->composition_parent)
        if (parent->trial) return TEMPO_ERR_STATE;
    if (r->ingress_dirty || (r->events_delegated && !r->dispatching_boundary)) return TEMPO_WAITING;
    if (!r->coordinated && !r->hybrid) {
        for (uint32_t i = 0; i < r->plan->n_parts; i++)
            if (!(r->parts[i].caps.features & TEMPO_FEATURE_REGISTERED_WORK))
                return tempo__runtime_fail(r, TEMPO_ERR_UNSUPPORTED,
                    "uncoordinated dispatch requires REGISTERED_WORK for participant '%s'", r->parts[i].ctx.name);
    }
    uint32_t director;
    peek = tempo__select_event(r,&director);
    if (!peek || peek->receive.time > r->execution_limit ||
        (peek->receive.time == r->execution_limit && !r->dispatching_boundary))
        return r->execution_limit < r->cfg.end ? TEMPO_WAITING : TEMPO_COMPLETE;
    if (director!=TEMPO_ID_ANY) {
        if (r->coordinated && (rc=tempo__runtime_event_ready(r,peek))!=TEMPO_OK) return rc;
        if (r->hybrid && (rc=tempo__hybrid_event_ready(r,peek,false))!=TEMPO_OK) return rc;
        if (peek->receive.microstep>r->cfg.max_microsteps)
            return tempo__runtime_fail(r,TEMPO_ERR_NON_CONVERGENT,"event director '%s' cycle at %llu:%u exceeds parent microstep limit %u",
                r->parts[director].ctx.name,(unsigned long long)peek->receive.time,peek->receive.microstep,r->cfg.max_microsteps);
        return dispatch_director(r,director);
    }
    if (peek->receive.microstep > r->cfg.max_microsteps)
        return tempo__runtime_fail(r, TEMPO_ERR_NON_CONVERGENT, "event cycle at %llu:%u exceeds microstep limit %u; '%s' -> '%s' connection %u", (unsigned long long)peek->receive.time, peek->receive.microstep, r->cfg.max_microsteps, (peek->source == TEMPO_ID_ANY || (peek->flags&TEMPO_MESSAGE_ROUTED)) ? "external/routed" : r->parts[peek->source].ctx.name, r->parts[peek->destination].ctx.name, peek->connection);
    if (r->coordinated) {
        int ready = tempo__runtime_event_ready(r, peek);
        if (ready != TEMPO_OK) return ready;
    }
    if (r->hybrid && (rc = tempo__hybrid_event_ready(r, peek,true)) != TEMPO_OK) return rc;
    if ((rc = tempo__periodic_before(r, peek)) < 0)
        return tempo__runtime_fail(r, rc, "periodic sample/activation preparation failed");
    tempo__dq_pop(&r->queue, &d);
    return tempo__runtime_react(r,d.record);
}
/* Own m on all paths; speculative callers retain an independent input copy. */
int tempo__runtime_react(tempo_runtime_t *r,tempo_message_t *m)
{
    tempo_runtime_part_t *p = &r->parts[m->destination];
    bool activation = (m->flags & TEMPO_MESSAGE_ACTIVATION) != 0;
    int rc=TEMPO_OK;
    if(p->permanent_finished) { free(m); return tempo__runtime_fail(r,TEMPO_ERR_PARTICIPANT,"participant '%s': input after terminal model outcome",p->ctx.name); }
    if ((activation && (!r->periodic || !(p->caps.features & TEMPO_FEATURE_PERIODIC))) ||
        (!activation && !(p->caps.features & TEMPO_FEATURE_EVENT))) {
        free(m); return tempo__runtime_fail(r,TEMPO_ERR_UNSUPPORTED,"participant '%s': unsupported reaction capability",p->ctx.name);
    }
    if (tempo_tag_cmp(m->receive,p->clocks.reached.reached)<0) {
        rc=tempo__runtime_fail(r,TEMPO_ERR_TIME_REGRESSION,"participant '%s': late event %llu at %llu:%u after %llu:%u",
            p->ctx.name,(unsigned long long)m->instance,(unsigned long long)m->receive.time,m->receive.microstep,
            (unsigned long long)p->clocks.reached.reached.time,p->clocks.reached.reached.microstep);
        free(m); return rc;
    }
    if (!r->executing) {
        if (r->n_committed==UINT32_MAX || p->commit_serial==UINT64_MAX) { free(m); return tempo__runtime_fail(r,TEMPO_ERR_OVERFLOW,"committed event counter exhausted"); }
        rc=TEMPO_RESERVE(&r->committed,&r->cap_committed,r->n_committed+1,tempo_message_t *);
        if (rc<0) { free(m); return tempo__runtime_fail(r,rc,"cannot reserve semantic trace"); }
    } else { m->flags|=TEMPO_MESSAGE_PROVISIONAL; m->trial=tempo__execution_serial(r->executing); }
    if (r->scope) { m->flags |= TEMPO_MESSAGE_PROVISIONAL; m->trial=tempo__scope_id(r->scope); }
    if (!activation) {
        tempo_slot_t *input = &p->inputs[m->destination_port];
        if (input->generation == UINT64_MAX) { free(m); return tempo__runtime_fail(r, TEMPO_ERR_OVERFLOW, "input generation overflow"); }
        input->generation++;
        memcpy(&input->scalar, &m->value.scalar, sizeof(input->scalar));
        input->len = m->value.size;
        if (input->len) memcpy(input->bytes, m->value.bytes, input->len);
    }
    r->active = m->destination; r->callback_tag = m->receive; r->cause = m->instance;
    r->in_callback = true; r->reacting=!activation; r->callback_order=m->order;
    rc = activation ? p->adapter.activate(p->self, m->receive) : p->adapter.event(p->self, m);
    r->in_callback = false; r->reacting=false;
    if (rc == TEMPO_OK && !r->failure) rc = tempo__runtime_validate_outputs(r, m->destination);
    if (rc != TEMPO_OK || r->failure) {
        tempo__runtime_clear_effects(r); free(m);
        return tempo__runtime_fail(r, rc, "participant '%s': event callback failed", p->ctx.name);
    }
    for (uint32_t i=0; i<p->ctx.n_outputs; i++) {
        if (p->outputs[i].generation == UINT64_MAX) {
            tempo__runtime_clear_effects(r); free(m);
            return tempo__runtime_fail(r, TEMPO_ERR_OVERFLOW, "participant '%s': output generation exhausted", p->ctx.name);
        }
        p->outputs[i].generation++;
    }
    bool terminal=r->callback_result!=NULL;
    if(terminal && !r->executing && (rc=tempo__results_reserve(r,1))<0) { free(m); return tempo__runtime_fail(r,rc,"cannot reserve committed model result"); }
    if ((rc = tempo__runtime_publish_effects(r)) < 0) { free(m); return rc; }
    if ((rc = tempo__periodic_after(r, m)) < 0) {
        free(m); return tempo__runtime_fail(r, rc, "periodic activation rescheduling failed");
    }
    p->clocks.reached.reached = p->clocks.speculative = m->receive;
    if (!r->scope && !r->executing) p->clocks.committed=m->receive;
    p->clocks.reached.phase = TEMPO_CLOSED_BOUNDARY;
    for (uint32_t i = 0; i < r->queue.n; i++) {
        const tempo_message_t *pending = r->queue.items[i].record;
        if (pending->destination == m->destination && tempo_tag_cmp(pending->receive, m->receive) == 0)
            p->clocks.reached.phase = TEMPO_PRE_EVENT;
    }
    p->clocks.reached.reason = terminal?TEMPO_FINISHED:TEMPO_EVENT;
    if(terminal) p->permanent_finished=true;
    if (!r->executing) r->committed[r->n_committed++] = m;
    if (!r->has_semantic_key || tempo_semantic_key_compare(&m->order,&r->latest_semantic_key)>0)
        r->latest_semantic_key=m->order;
    r->has_semantic_key=true;
    if (r->latest_reaction==TEMPO_TIME_NEVER || m->receive.time>r->latest_reaction) r->latest_reaction=m->receive.time;
    if (!r->executing) p->commit_serial++;
    if (r->hybrid) for (uint32_t i=0; i<r->plan->n_parts; i++) r->parts[i].boundary_ready = TEMPO_TIME_NEVER;
    if (activation) r->stats.activations++; else r->stats.events++;
    if (!r->scope && !r->executing) r->stats.committed++;
    tempo_observation_t o = { .kind = activation ? TEMPO_OBS_ACTIVATION : TEMPO_OBS_EVENT, .participant = m->destination, .tag = m->receive, .instance = m->instance, .trial = r->executing ? tempo__execution_serial(r->executing) : (r->scope ? tempo__scope_id(r->scope) : 0) };
    tempo_runtime_observe(r, &o);
    r->active = TEMPO_ID_ANY; r->cause = 0;
    if (r->executing) free(m);
    else if(r->callback_result) {
        tempo_model_result_t *result=r->callback_result; r->callback_result=NULL;
        rc=tempo__result_publish(r,result); if(rc<0) return rc;
    }
    return TEMPO_PROGRESSED;
}

int tempo_runtime_reset(tempo_runtime_t *r)
{
    if (!r || !r->started || r->in_callback) return TEMPO_ERR_STATE;
    for (uint32_t i = 0; i < r->plan->n_parts; i++)
        if (!(r->parts[i].caps.features & TEMPO_FEATURE_RESET))
            return tempo__runtime_fail(r, TEMPO_ERR_UNSUPPORTED, "participant '%s' lacks RESET", r->parts[i].ctx.name);
    if (r->epoch == UINT64_MAX) return tempo__runtime_fail(r, TEMPO_ERR_OVERFLOW, "run epoch exhausted");
    while (r->trial) tempo_trial_discard(r->trial);
    tempo__scope_release_all(r);
    tempo__speculation_free(r);
    tempo__results_clear(r);
    tempo__ingress_clear(r);
    tempo__runtime_release_checkpoints(r);
    tempo__runtime_clear_queue(r); tempo__runtime_clear_effects(r);
    for (uint32_t i = 0; i < r->n_committed; i++) free(r->committed[i]);
    r->n_committed = 0; r->n_observations = 0; r->failure = 0; r->error[0] = 0;
    r->finished = false; r->has_semantic_key=false; r->latest_reaction=TEMPO_TIME_NEVER; r->epoch++;
    bool coordinated = r->coordinated;
    tempo__runtime_coordination_free(r);
    memset(&r->stats, 0, sizeof(r->stats));
    /* Reset callbacks may register initial timers via their retained context. */
    r->initializing = true;
    for (uint32_t i = 0; i < r->plan->n_parts; i++) {
        tempo_runtime_part_t *p = &r->parts[i];
        p->emission = p->commit_serial = p->origin_sequence = 0;
        p->boundary_ready = TEMPO_TIME_NEVER;
        p->permanent_finished = p->request_pending = p->grant_pending = false; memset(&p->clocks, 0, sizeof(p->clocks));
        p->clocks.reached.reached = p->clocks.speculative = p->clocks.committed = tempo_tag(r->cfg.start, 0);
        for (uint32_t j = 0; j < p->ctx.n_inputs; j++) {
            p->inputs[j].generation = p->inputs[j].len = 0; p->inputs[j].scalar.raw = 0;
            if (p->inputs[j].capacity) memset(p->inputs[j].bytes, 0, p->inputs[j].capacity);
        }
        for (uint32_t j = 0; j < p->ctx.n_outputs; j++) {
            p->outputs[j].generation = p->outputs[j].len = 0; p->outputs[j].scalar.raw = 0;
            if (p->outputs[j].capacity) memset(p->outputs[j].bytes, 0, p->outputs[j].capacity);
        }
        if (p->ctx.n_inputs) memset(p->provenance, 0, p->ctx.n_inputs * sizeof(*p->provenance));
        r->active = i; r->callback_tag = tempo_tag(r->cfg.start, 0); r->cause = 0; r->in_callback = true;
        int rc = p->adapter.reset(p->self);
        r->in_callback = false;
        if (rc != TEMPO_OK || r->failure) return tempo__runtime_fail(r, rc, "participant '%s': reset failed", p->ctx.name);
        if ((rc = tempo__runtime_validate_outputs(r, i)) < 0 || (rc = tempo__runtime_publish_effects(r)) < 0) return rc;
    }
    r->initializing = false; r->active = TEMPO_ID_ANY;
    for (uint32_t i = 0; i < r->n_seeds; i++) {
        tempo_message_t *m = tempo__message_copy(r->seeds[i]);
        if (!m) return tempo__runtime_fail(r, TEMPO_ERR_NO_MEMORY, "cannot replay ingress");
        int allocated=tempo__next_instance(r,&m->instance); if (allocated<0) { free(m); return allocated; }
        m->epoch = r->epoch;
        int rc = tempo__runtime_enqueue(r, m);
        if (rc < 0) { free(m); return rc; }
    }
    int rc = tempo__periodic_reset(r);
    if (rc < 0) return tempo__runtime_fail(r, rc, "periodic reset failed");
    rc = coordinated ? tempo__runtime_coordination_reset(r) : TEMPO_OK;
    if (rc < 0) return rc;
    rc = r->policy.reset(r->policy_state);
    if (rc != TEMPO_OK) return tempo__runtime_fail(r, rc, "policy '%s': reset failed", r->policy.name);
    return TEMPO_OK;
}

uint64_t tempo_runtime_epoch(const tempo_runtime_t *r) { return r?r->epoch:0; }
bool tempo_runtime_pending_ingress(const tempo_runtime_t *r) { return r && r->ingress_dirty; }
void tempo__ingress_clear(tempo_runtime_t *r)
{
    for (uint32_t i=0;i<r->n_ingress;i++) {
        r->stats.state_bytes-=sizeof(tempo_message_t)+r->ingress[i]->value.size;
        free(r->ingress[i]);
    }
    free(r->ingress); r->ingress=NULL; r->n_ingress=r->cap_ingress=0; r->ingress_dirty=false;
}
static bool same_received(const tempo_message_t *a,const tempo_message_t *b)
{
    return a->instance==b->instance && a->epoch==b->epoch && a->origin_sequence==b->origin_sequence &&
        a->cause==b->cause && a->source==b->source && a->destination==b->destination &&
        a->source_port==b->source_port && a->destination_port==b->destination_port &&
        a->connection==b->connection && a->flags==b->flags && a->trial==b->trial &&
        !tempo_tag_cmp(a->production,b->production) && !tempo_tag_cmp(a->receive,b->receive) &&
        !tempo_semantic_key_compare(&a->order,&b->order) && tempo__payload_equal(&a->value,&b->value);
}
static int receive_mapped(tempo_runtime_t *r,uint64_t epoch,uint32_t id,uint32_t input,const tempo_message_t *message)
{
    if (!r || !message || id>=r->plan->n_parts) return TEMPO_ERR_INVALID_ARG;
    if (epoch!=r->epoch) return TEMPO_COORD_STALE;
    if (r->failure) return r->failure;
    if (!r->started || !r->scope || r->in_callback || r->coordinated || r->periodic) return TEMPO_ERR_STATE;
    tempo_port_desc_t port;
    if (tempo_plan_local_port(r->plan,id,TEMPO_PORT_INPUT,input,&port)<0) return TEMPO_ERR_INVALID_ARG;
    if (!(r->parts[id].caps.features&TEMPO_FEATURE_EVENT) ||
        (r->plan->input_writer[port.global_index]!=TEMPO_ID_ANY &&
         r->plan->exchange[r->plan->input_writer[port.global_index]].kind==TEMPO_COMM_SAMPLED))
        return tempo__runtime_fail(r,TEMPO_ERR_UNSUPPORTED,"routed event to '%s.%s' requires an exact event boundary",r->parts[id].ctx.name,port.name);
    if (!message->instance || !message->epoch || !message->origin_sequence ||
        message->receive.time==TEMPO_TIME_NEVER || message->receive.time<r->cfg.start ||
        tempo_tag_cmp(message->production,message->receive)>0 || tempo_tag_cmp(message->order.tag,message->receive) ||
        (message->flags & ~(TEMPO_MESSAGE_TIMER|TEMPO_MESSAGE_PROVISIONAL|TEMPO_MESSAGE_ROUTED)))
        return tempo__runtime_fail(r,TEMPO_ERR_PARTICIPANT,"malformed routed event %llu",(unsigned long long)message->instance);
    if (message->flags&TEMPO_MESSAGE_PROVISIONAL)
        return tempo__runtime_fail(r,TEMPO_ERR_UNSUPPORTED,"provisional routed input requires a cancellation ledger");
    int rc=payload_valid(r,&port,&message->value); if (rc<0) return rc;
    tempo_message_t mapped=*message; mapped.destination=id; mapped.destination_port=input; mapped.flags|=TEMPO_MESSAGE_ROUTED;
    tempo_runtime_part_t *destination=&r->parts[id];
    if (destination->event_child) {
        if (!tempo__scope_accepts(r->scope,id,&mapped))
            return tempo__runtime_fail(r,TEMPO_ERR_TIME_REGRESSION,"routed event precedes enclosing event-tree replay boundary");
        for (uint32_t i=0;i<destination->n_event_inputs;i++) {
            const tempo_boundary_map_t *map=&destination->event_inputs[i];
            if (map->parent_port!=input) continue;
            if (destination->event_input_kinds && destination->event_input_kinds[i]!=TEMPO_COMM_EVENT)
                return tempo__runtime_fail(r,TEMPO_ERR_UNSUPPORTED,"exact event cannot enter sampled composite boundary");
            rc=receive_mapped(destination->event_child,destination->event_child->epoch,
                map->child_participant,map->child_port,&mapped);
            if (rc==TEMPO_OK) r->ingress_dirty=true;
            return rc<0?tempo__runtime_fail(r,rc,"event composite ingress failed: %s",tempo_runtime_error(destination->event_child)):rc;
        }
        return TEMPO_ERR_CONFIG;
    }
    for (uint32_t i=0;i<r->n_ingress;i++) if (r->ingress[i]->instance==mapped.instance) {
        if (same_received(r->ingress[i],&mapped)) return TEMPO_COORD_DUPLICATE;
        return tempo__runtime_fail(r,TEMPO_ERR_PARTICIPANT,"conflicting routed instance %llu",(unsigned long long)mapped.instance);
    }
    for (uint32_t i=0;i<r->n_ingress;i++)
        if (!tempo_semantic_key_compare(&r->ingress[i]->order,&mapped.order))
            return tempo__runtime_fail(r,TEMPO_ERR_PARTICIPANT,"routed event semantic key collision between instances %llu and %llu",
                (unsigned long long)r->ingress[i]->instance,(unsigned long long)mapped.instance);
    for (uint32_t i=0;i<r->queue.n;i++) {
        const tempo_message_t *pending=r->queue.items[i].record;
        if (pending->instance==mapped.instance || !tempo_semantic_key_compare(&pending->order,&mapped.order))
            return tempo__runtime_fail(r,TEMPO_ERR_PARTICIPANT,"routed event collides with a locally pending instance/order");
    }
    const tempo_scope_t *scope=r->scope;
    if (!tempo__scope_accepts(scope,id,&mapped))
        return tempo__runtime_fail(r,TEMPO_ERR_TIME_REGRESSION,"routed event %llu at %llu:%u precedes the enclosing replay boundary",
            (unsigned long long)mapped.instance,(unsigned long long)mapped.receive.time,mapped.receive.microstep);
    if (r->n_ingress>=r->cfg.max_pending) return tempo__runtime_fail(r,TEMPO_ERR_OVERFLOW,"routed ingress retention limit %u reached",r->cfg.max_pending);
    size_t retained=sizeof(mapped)+(size_t)mapped.value.size;
    if (retained>UINT64_MAX-r->stats.state_bytes) return TEMPO_ERR_OVERFLOW;
    rc=TEMPO_RESERVE(&r->ingress,&r->cap_ingress,r->n_ingress+1,tempo_message_t *); if (rc<0) return rc;
    tempo_message_t *copy=tempo__message_copy(&mapped); if (!copy) return TEMPO_ERR_NO_MEMORY;
    r->ingress[r->n_ingress++]=copy; r->ingress_dirty=true;
    r->stats.state_bytes+=retained;
    if (r->stats.state_bytes>r->stats.state_peak) r->stats.state_peak=r->stats.state_bytes;
    return TEMPO_OK;
}

int tempo_runtime_receive(tempo_runtime_t *r,uint64_t epoch,uint32_t id,uint32_t input,const tempo_message_t *message)
{
    /* Ownership transferred to a composite permits borrowed inspection only.
     * Enter through the root so every enclosing replay prefix is checked. */
    if (r && r->composition_parent) return TEMPO_ERR_STATE;
    return receive_mapped(r,epoch,id,input,message);
}
