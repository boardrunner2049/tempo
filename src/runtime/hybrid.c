#include "runtime_internal.h"

int tempo_runtime_enable_hybrid(tempo_runtime_t *r)
{
    if (!r) return TEMPO_ERR_INVALID_ARG;
    if (r->failure) return r->failure;
    if (r->speculation || r->started || r->initializing || r->in_callback || r->trial || r->periodic || r->coordinated || r->hybrid) return TEMPO_ERR_STATE;
    for (uint32_t i=0;i<r->plan->n_parts;i++) {
        tempo_runtime_part_t *p=&r->parts[i];
        if (!p->initialized) return TEMPO_ERR_STATE;
        uint64_t need=TEMPO_FEATURE_RESTORE_COMPLETE|TEMPO_FEATURE_STAGED_EFFECTS;
        if (p->adapter.advance) need|=TEMPO_FEATURE_VARIABLE_STEP|TEMPO_FEATURE_PRE_EVENT|TEMPO_FEATURE_BOUNDARY_EVENTS;
        else need|=TEMPO_FEATURE_REGISTERED_WORK|TEMPO_FEATURE_EVENT;
        if ((p->caps.features&need)!=need || p->caps.period)
            return tempo__runtime_fail(r,TEMPO_ERR_UNSUPPORTED,
                "hybrid participant '%s': requires complete staged restoration and variable pre-event stepping with BOUNDARY_EVENTS, or registered event work; required periodic rates need a local periodic director",p->ctx.name);
    }
    for (uint32_t i=0;i<r->plan->n_routes;i++) {
        const tempo_route_t *route=&r->plan->routes[i];
        tempo_runtime_part_t *p=&r->parts[route->dst_participant];
        if (r->plan->exchange[i].kind==TEMPO_COMM_EVENT && !(p->caps.features&TEMPO_FEATURE_EVENT))
            return tempo__runtime_fail(r,TEMPO_ERR_UNSUPPORTED,"hybrid connection %u to '%s': exact reaction capability EVENT required",i,p->ctx.name);
        if (r->plan->exchange[i].kind==TEMPO_COMM_SAMPLED && !(p->caps.features&TEMPO_FEATURE_CONSTANT_INPUT))
            return tempo__runtime_fail(r,TEMPO_ERR_UNSUPPORTED,"hybrid connection %u to '%s': constant approximation capability required",i,p->ctx.name);
    }
    for (uint32_t i=0;i<r->queue.n;i++) {
        const tempo_message_t *m=r->queue.items[i].record;
        if (m->receive.time>=r->cfg.end) continue;
        tempo_runtime_part_t *p=&r->parts[m->destination];
        uint32_t writer=r->plan->input_writer[r->plan->parts[m->destination].input_base+m->destination_port];
        if (!(p->caps.features&TEMPO_FEATURE_EVENT) ||
            (writer!=TEMPO_ID_ANY && r->plan->exchange[writer].kind==TEMPO_COMM_SAMPLED))
            return tempo__runtime_fail(r,TEMPO_ERR_UNSUPPORTED,"hybrid participant '%s': exact ingress requires EVENT and an explicit event port, not an implicit sample conversion",p->ctx.name);
        for (uint32_t id=0;id<r->plan->n_parts;id++) if (r->parts[id].adapter.advance &&
            (m->receive.time-r->cfg.start)%r->parts[id].caps.resolution)
            return tempo__runtime_fail(r,TEMPO_ERR_UNSUPPORTED,"hybrid event at %llu: participant '%s' cannot honor boundary resolution",(unsigned long long)m->receive.time,r->parts[id].ctx.name);
    }
    r->hybrid=true;
    return TEMPO_OK;
}
int tempo__hybrid_event_ready(tempo_runtime_t *r, const tempo_message_t *m, bool local)
{
    for (uint32_t i=0;i<r->plan->n_parts;i++) {
        tempo_runtime_part_t *p=&r->parts[i];
        if (p->clocks.reached.reached.time>m->receive.time)
            return tempo__runtime_fail(r,TEMPO_ERR_TIME_REGRESSION,"hybrid participant '%s' overran exact boundary %llu",p->ctx.name,(unsigned long long)m->receive.time);
        if (p->clocks.reached.reached.time<m->receive.time || p->boundary_ready!=m->receive.time) return TEMPO_WAITING;
    }
    /* A director exposes its leaf record unchanged. Its destination/port IDs
     * belong to the child plan, not this enclosing runtime. The child validates
     * its local input when the parent delegates the closed reaction. */
    if (!local) return TEMPO_OK;
    uint32_t writer=r->plan->input_writer[r->plan->parts[m->destination].input_base+m->destination_port];
    if (writer!=TEMPO_ID_ANY && r->plan->exchange[writer].kind==TEMPO_COMM_SAMPLED)
        return tempo__runtime_fail(r,TEMPO_ERR_UNSUPPORTED,"hybrid exact event cannot overwrite sampled connection %u without an explicit conversion",writer);
    return TEMPO_OK;
}
int tempo_runtime_probe_boundary(tempo_runtime_t *r, uint32_t id)
{
    if (!r || id>=r->plan->n_parts) return TEMPO_ERR_INVALID_ARG;
    if (r->failure) return r->failure;
    if (!r->started || !r->hybrid || r->in_callback || r->trial || r->n_effects || r->ingress_dirty) return TEMPO_ERR_STATE;
    tempo_runtime_part_t *p=&r->parts[id];
    tempo_time_t time=p->clocks.reached.reached.time;
    for (uint32_t i=0;i<r->plan->n_parts;i++) if (r->parts[i].clocks.reached.reached.time!=time)
        return tempo__runtime_fail(r,TEMPO_ERR_STATE,"hybrid discovery requires a common pre-event state; '%s' is at %llu",r->parts[i].ctx.name,(unsigned long long)r->parts[i].clocks.reached.reached.time);
    const tempo_message_t *pending=tempo_runtime_peek(r);
    if (pending && pending->receive.time<time)
        return tempo__runtime_fail(r,TEMPO_ERR_TIME_REGRESSION,"hybrid discovery found an overrun queued event at %llu",(unsigned long long)pending->receive.time);
    tempo_sample_view_t *view=NULL;
    int rc=tempo_sample_view_capture(r,&view);
    if (rc<0) return tempo__runtime_fail(r,rc,"cannot capture boundary input view");
    rc=tempo__sample_view_hold(r,view,id,time,time);
    if (rc<0) { tempo_sample_view_free(view); return rc; }
    if (!p->adapter.advance) {
        tempo_sample_view_free(view);
        if (p->commit_serial==UINT64_MAX) return TEMPO_ERR_OVERFLOW;
        p->commit_serial++; p->boundary_ready=time; return TEMPO_OK;
    }
    tempo_tag_t tag=p->clocks.reached.reached;
    for (uint32_t i=0;i<p->ctx.n_inputs;i++) if (p->provenance[i].valid && tempo_tag_cmp(p->provenance[i].sample,tag)>0) {
        const tempo_sample_provenance_t *input=&p->provenance[i];
        /* An enclosing numerical director may supply an endpoint estimate for
         * this interval. Its provenance is not an exact event timestamp. */
        if (input->sample.time>time && input->rule==TEMPO_SAMPLE_CONSTANT &&
            input->interval_start<=time && input->interval_end>=time) continue;
        tag=input->sample;
    }
    if (tag.time!=time) { tempo_sample_view_free(view); return tempo__runtime_fail(r,TEMPO_ERR_STATE,"hybrid boundary input originates in the future"); }
    r->active=id; r->callback_tag=tag; r->cause=0; r->in_callback=true;
    rc=p->adapter.boundary(p->self,tag);
    r->in_callback=false; r->active=TEMPO_ID_ANY;
    if (rc==TEMPO_OK && !r->failure) rc=tempo__runtime_validate_outputs(r,id);
    if (rc==TEMPO_OK && !r->failure) for (uint32_t i=0;i<p->ctx.n_outputs;i++) {
        tempo_payload_t before,after; tempo_sample_provenance_t provenance;
        tempo_sample_view_value(view,r->plan->parts[id].output_base+i,&before,&provenance);
        tempo_runtime_value(r,id,TEMPO_PORT_OUTPUT,i,&after);
        if (!tempo__payload_equal(&before,&after) || provenance.generation!=p->outputs[i].generation) { rc=tempo__runtime_fail(r,TEMPO_ERR_PARTICIPANT,"participant '%s': boundary discovery changed outputs instead of registering an event reaction",p->ctx.name); break; }
    }
    tempo_sample_view_free(view);
    if (rc!=TEMPO_OK || r->failure) { tempo__runtime_clear_effects(r); return tempo__runtime_fail(r,rc,"participant '%s': boundary discovery failed",p->ctx.name); }
    for (uint32_t i=0;i<r->n_effects;i++) if (r->n_committed &&
        tempo_semantic_key_compare(&r->effects[i]->order,&r->committed[r->n_committed-1]->order)<=0) {
        tempo__runtime_clear_effects(r);
        return tempo__runtime_fail(r,TEMPO_ERR_PARTICIPANT,"participant '%s': boundary discovery violated an already closed event order",p->ctx.name);
    }
    if (p->commit_serial==UINT64_MAX) { tempo__runtime_clear_effects(r); return TEMPO_ERR_OVERFLOW; }
    if ((rc=tempo__runtime_publish_effects(r))<0) return rc;
    p->commit_serial++; p->boundary_ready=time;
    tempo_observation_t o={.kind=TEMPO_OBS_BOUNDARY,.participant=id,.tag=tag}; tempo_runtime_observe(r,&o);
    return TEMPO_OK;
}

int tempo_runtime_delegate_events(tempo_runtime_t *r)
{
    if (!r) return TEMPO_ERR_INVALID_ARG;
    if (r->failure) return r->failure;
    if (!r->started || !r->hybrid || r->in_callback || r->trial || r->scope || r->n_effects || r->n_committed)
        return TEMPO_ERR_STATE;
    for (uint32_t i=0;i<r->plan->n_parts;i++)
        if (r->parts[i].commit_serial || tempo_tag_cmp(r->parts[i].clocks.reached.reached,tempo_tag(r->cfg.start,0)))
            return TEMPO_ERR_STATE;
    r->events_delegated=true; return TEMPO_OK;
}
bool tempo_runtime_events_delegated(const tempo_runtime_t *r) { return r && r->events_delegated; }
int tempo_runtime_dispatch_boundary(tempo_runtime_t *r,tempo_tag_t boundary)
{
    if (!r) return TEMPO_ERR_INVALID_ARG;
    if (r->failure) return r->failure;
    if (!r->started || !r->hybrid || !r->events_delegated || r->in_callback || r->trial ||
        r->dispatching_boundary || r->n_effects || r->ingress_dirty) return TEMPO_ERR_STATE;
    const tempo_message_t *pending=tempo_runtime_peek(r);
    if (!pending || tempo_tag_cmp(pending->receive,boundary) || boundary.time>r->execution_limit || boundary.time>=r->cfg.end)
        return TEMPO_ERR_INVALID_ARG;
    r->dispatching_boundary=true;
    int rc=tempo_runtime_dispatch(r);
    r->dispatching_boundary=false;
    return rc;
}
