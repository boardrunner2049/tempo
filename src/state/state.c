#include "../runtime/runtime_internal.h"

struct tempo_checkpoint {
    tempo_runtime_t *owner;
    uint32_t participant;
    uint64_t emission, commit_serial;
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
    /* A local snapshot is usable for numerical trials. Optimistic restoration
     * will require an explicit uncommitted context; never rewind committed
     * event work with this service. */
    if (p->grant_pending || cp->commit_serial != p->commit_serial ||
        tempo_tag_cmp(cp->clocks.reached.reached, p->clocks.committed) < 0)
        return tempo__runtime_fail(r, TEMPO_ERR_STATE, "participant '%s': restore would cross committed frontier", p->ctx.name);
    int rc = p->adapter.restore_state(p->self, cp->token);
    if (rc != TEMPO_OK) return tempo__runtime_fail(r, rc, "participant '%s': restore failed", p->ctx.name);
    tempo__slots_copy(p->inputs, cp->inputs, p->ctx.n_inputs);
    tempo__slots_copy(p->outputs, cp->outputs, p->ctx.n_outputs);
    if (p->ctx.n_inputs) memcpy(p->provenance, cp->provenance, p->ctx.n_inputs * sizeof(*p->provenance));
    p->emission = cp->emission; p->clocks = cp->clocks;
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
