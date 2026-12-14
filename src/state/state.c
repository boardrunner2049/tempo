#include "../runtime/runtime_internal.h"

struct tempo_checkpoint {
    tempo_runtime_t *owner;
    uint32_t participant;
    uint64_t emission, commit_serial;
    tempo_time_t boundary_ready;
    bool permanent_finished, request_pending;
    tempo_progress_state_t clocks;
    void *token;
    size_t bytes;
    tempo_slot_t *inputs, *outputs;
    uint8_t *input_bytes, *output_bytes;
    tempo_sample_provenance_t *provenance;
    struct tempo_checkpoint *next;
};

int tempo_participant_save(tempo_runtime_t *r, uint32_t id, tempo_checkpoint_t **out)
{
    tempo_checkpoint_t *cp;
    int rc;
    if (!r || !out || id >= r->plan->n_parts) return TEMPO_ERR_INVALID_ARG;
    *out = NULL;
    if (!r->started || r->in_callback) return TEMPO_ERR_STATE;
    tempo_runtime_part_t *p = &r->parts[id];
    if (p->grant_pending) return tempo__runtime_fail(r, TEMPO_ERR_STATE, "participant '%s': cannot snapshot an outstanding irreversible grant", p->ctx.name);
    if (!(p->caps.features & TEMPO_FEATURE_RESTORE_COMPLETE))
        return tempo__runtime_fail(r, TEMPO_ERR_UNSUPPORTED, "participant '%s': complete restoration required", p->ctx.name);
    cp = calloc(1, sizeof(*cp));
    if (!cp) return tempo__runtime_fail(r, TEMPO_ERR_NO_MEMORY, "cannot allocate checkpoint");
    cp->owner = r; cp->participant = id;
    rc = p->adapter.save_state(p->self, &cp->token, &cp->bytes);
    if (rc != TEMPO_OK || !cp->token) { rc = rc < 0 ? rc : TEMPO_ERR_PARTICIPANT; goto fail; }
    rc = tempo__slots_new(p->ctx.input_desc, p->ctx.n_inputs, &cp->inputs, &cp->input_bytes);
    if (rc < 0) goto fail;
    rc = tempo__slots_new(p->ctx.output_desc, p->ctx.n_outputs, &cp->outputs, &cp->output_bytes);
    if (rc < 0) goto fail;
    if (p->ctx.n_inputs) {
        cp->provenance = malloc(p->ctx.n_inputs * sizeof(*cp->provenance));
        if (!cp->provenance) { rc = TEMPO_ERR_NO_MEMORY; goto fail; }
        memcpy(cp->provenance, p->provenance, p->ctx.n_inputs * sizeof(*cp->provenance));
    }
    tempo__slots_copy(cp->inputs, p->inputs, p->ctx.n_inputs);
    tempo__slots_copy(cp->outputs, p->outputs, p->ctx.n_outputs);
    /* Count both adapter storage and the runtime-owned restored state. */
    size_t owned = sizeof(*cp) + (size_t)(p->ctx.n_inputs + p->ctx.n_outputs) * sizeof(tempo_slot_t)
                   + (size_t)p->ctx.n_inputs * sizeof(tempo_sample_provenance_t);
    for (uint32_t i = 0; i < p->ctx.n_inputs; i++) owned += p->ctx.input_desc[i].max_bytes;
    for (uint32_t i = 0; i < p->ctx.n_outputs; i++) owned += p->ctx.output_desc[i].max_bytes;
    if (cp->bytes > SIZE_MAX - owned || cp->bytes + owned > UINT64_MAX - r->stats.state_bytes) {
        rc = TEMPO_ERR_OVERFLOW; goto fail;
    }
    cp->bytes += owned;
    cp->boundary_ready = p->boundary_ready;
    cp->emission = p->emission; cp->commit_serial = p->commit_serial; cp->clocks = p->clocks;
    cp->permanent_finished = p->permanent_finished; cp->request_pending = p->request_pending;
    cp->next = r->checkpoints; r->checkpoints = cp;
    r->stats.checkpoints++; r->stats.state_bytes += cp->bytes;
    if (r->stats.state_bytes > r->stats.state_peak) r->stats.state_peak = r->stats.state_bytes;
    tempo_observation_t o = { .kind = TEMPO_OBS_CHECKPOINT, .participant = id, .tag = cp->clocks.reached.reached };
    tempo_runtime_observe(r, &o);
    *out = cp;
    return TEMPO_OK;
fail:
    if (cp->token) p->adapter.release_state(p->self, cp->token);
    free(cp->inputs); free(cp->input_bytes); free(cp->outputs); free(cp->output_bytes); free(cp->provenance); free(cp);
    return tempo__runtime_fail(r, rc, "participant '%s': checkpoint failed", p->ctx.name);
}
int tempo_participant_restore(tempo_runtime_t *r, const tempo_checkpoint_t *cp)
{
    if (!r || !cp || cp->owner != r) return TEMPO_ERR_INVALID_ARG;
    if (!r->started || r->in_callback) return TEMPO_ERR_STATE;
    tempo_runtime_part_t *p = &r->parts[cp->participant];
    /* Only the validated LP history service may restore a base checkpoint
     * preceding its current frontier. Its target event remains uncommitted;
     * committed clock/serial are preserved below. Ordinary calls cannot rewind
     * accepted event work. */
    if (p->grant_pending || (!r->scope_restoring && r->speculation_restore!=cp && (cp->commit_serial != p->commit_serial ||
        tempo_tag_cmp(cp->clocks.reached.reached, p->clocks.committed) < 0)))
        return tempo__runtime_fail(r, TEMPO_ERR_STATE, "participant '%s': restore would cross committed frontier", p->ctx.name);
    int rc = p->adapter.restore_state(p->self, cp->token);
    if (rc != TEMPO_OK) return tempo__runtime_fail(r, rc, "participant '%s': restore failed", p->ctx.name);
    tempo__slots_copy(p->inputs, cp->inputs, p->ctx.n_inputs);
    tempo__slots_copy(p->outputs, cp->outputs, p->ctx.n_outputs);
    if (p->ctx.n_inputs) memcpy(p->provenance, cp->provenance, p->ctx.n_inputs * sizeof(*p->provenance));
    tempo_tag_t committed=p->clocks.committed;
    uint64_t serial=p->commit_serial;
    p->emission = cp->emission; p->clocks = cp->clocks;
    p->boundary_ready = cp->boundary_ready; p->commit_serial = cp->commit_serial;
    if (r->speculation_restore==cp) { p->clocks.committed=committed; p->commit_serial=serial; }
    p->permanent_finished = cp->permanent_finished; p->request_pending = cp->request_pending;
    r->stats.restores++;
    tempo_observation_t o = { .kind = TEMPO_OBS_RESTORE, .participant = cp->participant, .tag = p->clocks.reached.reached };
    tempo_runtime_observe(r, &o);
    return TEMPO_OK;
}
void tempo_checkpoint_release(tempo_checkpoint_t *cp)
{
    if (!cp) return;
    tempo_runtime_t *r = cp->owner;
    tempo_checkpoint_t **link = &r->checkpoints;
    while (*link && *link != cp) link = &(*link)->next;
    if (!*link) return;
    *link = cp->next;
    tempo_runtime_part_t *p = &r->parts[cp->participant];
    p->adapter.release_state(p->self, cp->token);
    r->stats.releases++; r->stats.state_bytes -= cp->bytes;
    tempo_observation_t o = { .kind = TEMPO_OBS_RELEASE, .participant = cp->participant, .tag = p->clocks.reached.reached };
    tempo_runtime_observe(r, &o);
    free(cp->inputs); free(cp->input_bytes); free(cp->outputs); free(cp->output_bytes); free(cp->provenance); free(cp);
}
void tempo__runtime_release_checkpoints(tempo_runtime_t *r)
{
    while (r->checkpoints) tempo_checkpoint_release(r->checkpoints);
}

struct tempo_scope {
    tempo_runtime_t *owner;
    tempo_scope_t *parent;
    uint64_t id;
    uint32_t depth, saved, count, committed_base, ingress_base;
    tempo_checkpoint_t **states;
    tempo_message_t **pending;
    void *policy_token;
    size_t bytes;
    tempo_time_t limit, latest_reaction;
    bool finished, accounted, has_semantic_key;
    tempo_semantic_key_t latest_semantic_key;
};
uint64_t tempo__scope_id(const tempo_scope_t *s) { return s ? s->id : 0; }
size_t tempo__scope_committed_count(const tempo_runtime_t *r)
{
    const tempo_scope_t *s=r->scope;
    if (!s) return r->n_committed;
    while (s->parent) s=s->parent;
    return s->committed_base;
}
static void scope_release(tempo_scope_t *s)
{
    tempo_runtime_t *r=s->owner;
    for (uint32_t i=0;i<s->saved;i++) tempo_checkpoint_release(s->states[i]);
    for (uint32_t i=0;i<s->count;i++) free(s->pending[i]);
    if (s->policy_token) r->policy.release_state(r->policy_state,s->policy_token);
    if (s->accounted) r->stats.state_bytes-=s->bytes;
    if (r->scope==s) r->scope=s->parent;
    free(s->states); free(s->pending); free(s);
}
void tempo__scope_release_all(tempo_runtime_t *r)
{
    while (r->scope) scope_release(r->scope);
}
/* Release invalidated nested scope tokens without accepting their results.
 * Used during ancestor restoration/failure cleanup; receipt ledgers survive. */
void tempo__scope_abandon(tempo_scope_t *s)
{
    tempo_runtime_t *r=s->owner; tempo_scope_t *active=r->scope;
    while (active && active!=s) active=active->parent;
    if (!active) return;
    while (r->trial) tempo_trial_discard(r->trial);
    while (r->scope!=s) scope_release(r->scope);
    scope_release(s);
}
int tempo_scope_begin(tempo_runtime_t *r,tempo_scope_t **out)
{
    if (!r || !out) return TEMPO_ERR_INVALID_ARG;
    *out=NULL;
    if (r->failure) return r->failure;
    if (!r->started || r->in_callback || r->trial || r->n_effects || r->ingress_dirty) return TEMPO_ERR_STATE;
    if (r->results_enabled || r->speculation || r->coordinated || r->periodic || !r->policy.save_state)
        return tempo__runtime_fail(r,TEMPO_ERR_UNSUPPORTED,
            "enclosing scope: policy '%s' lacks complete director/coordination restoration",r->policy.name);
    if ((r->scope && r->scope->depth==64) || r->next_trial==UINT64_MAX) return TEMPO_ERR_OVERFLOW;
    for (uint32_t i=0;i<r->plan->n_parts;i++) {
        tempo_runtime_part_t *p=&r->parts[i];
        if (p->grant_pending) return TEMPO_ERR_STATE;
        uint64_t need=TEMPO_FEATURE_RESTORE_COMPLETE|TEMPO_FEATURE_STAGED_EFFECTS;
        if ((p->caps.features&need)!=need) return tempo__runtime_fail(r,TEMPO_ERR_UNSUPPORTED,
            "enclosing scope: participant '%s' requires complete restoration and staged effects",p->ctx.name);
    }
    tempo_scope_t *s=calloc(1,sizeof(*s));
    if (!s) return TEMPO_ERR_NO_MEMORY;
    s->owner=r; s->parent=r->scope; s->depth=s->parent?s->parent->depth+1:1;
    s->limit=r->execution_limit; s->latest_reaction=r->latest_reaction;
    s->has_semantic_key=r->has_semantic_key; s->latest_semantic_key=r->latest_semantic_key;
    s->finished=r->finished; s->committed_base=r->n_committed; s->ingress_base=r->n_ingress;
    s->states=calloc(r->plan->n_parts?r->plan->n_parts:1,sizeof(*s->states));
    s->pending=calloc(r->queue.n?r->queue.n:1,sizeof(*s->pending));
    int rc=TEMPO_ERR_NO_MEMORY;
    if (!s->states || !s->pending) goto failed;
    size_t policy_bytes=0;
    rc=r->policy.save_state(r->policy_state,&s->policy_token,&policy_bytes);
    if (rc!=TEMPO_OK || !s->policy_token) { if (rc>=0) rc=TEMPO_ERR_STATE; goto failed; }
    s->bytes=sizeof(*s)+(size_t)r->plan->n_parts*sizeof(*s->states)+(size_t)r->queue.n*sizeof(*s->pending);
    if (policy_bytes>SIZE_MAX-s->bytes) { rc=TEMPO_ERR_OVERFLOW; goto failed; }
    s->bytes+=policy_bytes;
    for (uint32_t i=0;i<r->queue.n;i++) {
        const tempo_message_t *m=r->queue.items[i].record;
        size_t bytes=sizeof(*m)+(size_t)m->value.size;
        if (bytes>SIZE_MAX-s->bytes) { rc=TEMPO_ERR_OVERFLOW; goto failed; }
        s->pending[i]=tempo__message_copy(m);
        if (!s->pending[i]) { rc=TEMPO_ERR_NO_MEMORY; goto failed; }
        s->count++; s->bytes+=bytes;
    }
    for (uint32_t i=0;i<r->plan->n_parts;i++) {
        rc=tempo_participant_save(r,i,&s->states[i]); if (rc<0) goto failed;
        s->saved++;
    }
    if (s->bytes>UINT64_MAX-r->stats.state_bytes) { rc=TEMPO_ERR_OVERFLOW; goto failed; }
    r->stats.state_bytes+=s->bytes; s->accounted=true;
    if (r->stats.state_bytes>r->stats.state_peak) r->stats.state_peak=r->stats.state_bytes;
    s->id=++r->next_trial; r->scope=s; *out=s;
    tempo_observation_t observation={.kind=TEMPO_OBS_CHECKPOINT,.participant=TEMPO_ID_ANY,.trial=s->id};
    tempo_runtime_observe(r,&observation); return TEMPO_OK;
failed:
    scope_release(s); return rc;
}
static bool scope_accepts(const tempo_scope_t *s,uint32_t id,const tempo_message_t *m)
{
    if (id>=s->saved || tempo_tag_cmp(m->receive,s->states[id]->clocks.reached.reached)<0) return false;
    /* Event/ hybrid scopes preserve the previously finalized global key prefix. */
    if (s->has_semantic_key && tempo_semantic_key_compare(&m->order,&s->latest_semantic_key)<=0) return false;
    return true;
}
bool tempo__scope_accepts(const tempo_scope_t *s,uint32_t id,const tempo_message_t *m)
{
    if (!s) return false;
    while (s->parent) s=s->parent;
    return scope_accepts(s,id,m);
}
/* Validate all descendant receipt knowledge before mutating any sibling.
 * A parent's accepted semantic prefix also constrains a locally idle child. */
int tempo__scope_validate_rewind(const tempo_scope_t *s,const tempo_semantic_key_t *floor)
{
    if (!s || s->owner->in_callback) return TEMPO_ERR_STATE;
    tempo_runtime_t *r=s->owner; const tempo_scope_t *active=r->scope;
    while (active && active!=s) active=active->parent;
    if (!active) return TEMPO_ERR_STATE;
    if (s->has_semantic_key && (!floor || tempo_semantic_key_compare(&s->latest_semantic_key,floor)>0)) floor=&s->latest_semantic_key;
    for (uint32_t i=s->ingress_base;i<r->n_ingress;i++)
        if (!scope_accepts(s,r->ingress[i]->destination,r->ingress[i]) ||
            (floor && tempo_semantic_key_compare(&r->ingress[i]->order,floor)<=0)) return TEMPO_ERR_TIME_REGRESSION;
    if ((uint64_t)s->count+r->n_ingress-s->ingress_base>r->cfg.max_pending) return TEMPO_ERR_OVERFLOW;
    for (uint32_t i=0;i<s->saved;i++) if (r->parts[i].event_child) {
        int rc=tempo__composite_validate_restore(s->states[i]->token,floor); if (rc<0) return rc;
    }
    return TEMPO_OK;
}
int tempo_scope_rewind(tempo_scope_t *s)
{
    int valid=tempo__scope_validate_rewind(s,NULL); if (valid<0) return valid;
    tempo_runtime_t *r=s->owner;
    /* Allocate the replacement queue before changing state. */
    tempo_delivery_queue_t queue; tempo__dq_init(&queue,NULL);
    int rc=TEMPO_OK;
    for (uint32_t i=0;i<s->count;i++) {
        tempo_message_t *m=tempo__message_copy(s->pending[i]);
        if (!m) { rc=TEMPO_ERR_NO_MEMORY; goto failed_queue; }
        tempo_delivery_t d={.time=m->receive.time,._pad=m->receive.microstep,
            .route=m->order.source,.seq=m->order.emission,.record=m};
        rc=tempo__dq_push(&queue,&d,NULL,0);
        if (rc<0) { free(m); goto failed_queue; }
    }
    for (uint32_t i=s->ingress_base;i<r->n_ingress;i++) {
        tempo_message_t *m=tempo__message_copy(r->ingress[i]);
        if (!m) { rc=TEMPO_ERR_NO_MEMORY; goto failed_queue; }
        tempo_delivery_t d={.time=m->receive.time,._pad=m->receive.microstep,
            .route=m->order.source,.seq=m->order.emission,.record=m};
        rc=tempo__dq_push(&queue,&d,NULL,0);
        if (rc<0) { free(m); goto failed_queue; }
    }
    while (r->trial) {
        rc=tempo_trial_discard(r->trial); if (rc<0) goto failed_queue;
    }
    tempo__runtime_clear_effects(r);
    while (r->scope!=s) scope_release(r->scope);
    rc=r->policy.restore_state(r->policy_state,s->policy_token);
    if (rc!=TEMPO_OK) { rc=tempo__runtime_fail(r,rc,"policy '%s': enclosing scope restore failed",r->policy.name); goto failed_queue; }
    r->scope_restoring=true;
    for (uint32_t i=0;i<s->saved;i++) {
        rc=tempo_participant_restore(r,s->states[i]); if (rc<0) break;
    }
    r->scope_restoring=false;
    if (rc<0) goto failed_queue;
    tempo__runtime_clear_queue(r); tempo__dq_free(&r->queue); r->queue=queue;
    while (r->n_committed>s->committed_base) free(r->committed[--r->n_committed]);
    r->execution_limit=s->limit; r->latest_reaction=s->latest_reaction; r->finished=s->finished;
    r->ingress_dirty=false; r->has_semantic_key=s->has_semantic_key; r->latest_semantic_key=s->latest_semantic_key;
    const tempo_message_t *pending=tempo_runtime_peek(r);
    if (pending && pending->receive.time<r->cfg.end) r->finished=false;
    tempo_observation_t observation={.kind=TEMPO_OBS_RESTORE,.participant=TEMPO_ID_ANY,.trial=s->id};
    tempo_runtime_observe(r,&observation); return TEMPO_OK;
failed_queue:
    for (uint32_t i=0;i<queue.n;i++) free(queue.items[i].record);
    tempo__dq_free(&queue); return rc;
}
int tempo_scope_accept(tempo_scope_t *s)
{
    if (!s || s->owner->scope!=s) return TEMPO_ERR_STATE;
    tempo_runtime_t *r=s->owner;
    if (r->failure) return r->failure;
    if (r->in_callback || r->trial || r->n_effects || r->ingress_dirty) return TEMPO_ERR_STATE;
    if (!s->parent) {
        for (uint32_t i=0;i<r->plan->n_parts;i++) r->parts[i].clocks.committed=r->parts[i].clocks.reached.reached;
        for (uint32_t i=s->committed_base;i<r->n_committed;i++) r->committed[i]->flags&=~TEMPO_MESSAGE_PROVISIONAL;
        for (uint32_t i=0;i<r->queue.n;i++) ((tempo_message_t *)r->queue.items[i].record)->flags&=~TEMPO_MESSAGE_PROVISIONAL;
        r->stats.committed+=r->n_committed-s->committed_base;
    }
    tempo_observation_t observation={.kind=s->parent?TEMPO_OBS_PROVISIONAL_ACCEPT:TEMPO_OBS_COMMIT,
        .participant=TEMPO_ID_ANY,.trial=s->id};
    tempo_runtime_observe(r,&observation); scope_release(s); return TEMPO_OK;
}
int tempo_scope_discard(tempo_scope_t *s)
{
    if (!s || s->owner->scope!=s || s->owner->in_callback) return TEMPO_ERR_STATE;
    int rc=tempo_scope_rewind(s); if (rc==TEMPO_OK) scope_release(s); return rc;
}
