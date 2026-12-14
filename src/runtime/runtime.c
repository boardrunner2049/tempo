#include "runtime_internal.h"
#include <math.h>
#include <stdarg.h>
#include <stdio.h>

int tempo__runtime_fail(tempo_runtime_t *r, int status, const char *format, ...)
{
    va_list args;
    if (!r) return TEMPO_ERR_INVALID_ARG;
    if (r->failure) return r->failure;
    if (status >= 0) status = TEMPO_ERR_STATE;
    va_start(args, format);
    vsnprintf(r->error, sizeof(r->error), format, args);
    va_end(args);
    r->failure = status;
    tempo_observation_t o = { .kind = TEMPO_OBS_FAILURE, .participant = r->active,
                               .tag = r->callback_tag };
    tempo_runtime_observe(r, &o);
    return status;
}
int tempo_runtime_fail(tempo_runtime_t *r, int status, const char *message)
{
    return tempo__runtime_fail(r, status, "%s", message ? message : "policy failure");
}

int tempo__slots_new(const tempo_port_desc_t *desc, uint32_t n,
                     tempo_slot_t **slots, uint8_t **bytes)
{
    size_t total = 0, offset = 0;
    *slots = NULL;
    *bytes = NULL;
    for (uint32_t i = 0; i < n; i++) {
        if (desc[i].max_bytes > SIZE_MAX - total) return TEMPO_ERR_OVERFLOW;
        total += desc[i].max_bytes;
    }
    if (n && !(*slots = calloc(n, sizeof(**slots)))) return TEMPO_ERR_NO_MEMORY;
    if (total && !(*bytes = calloc(total, 1))) {
        free(*slots); *slots = NULL;
        return TEMPO_ERR_NO_MEMORY;
    }
    for (uint32_t i = 0; i < n; i++) {
        (*slots)[i].capacity = desc[i].max_bytes;
        if (desc[i].max_bytes) (*slots)[i].bytes = *bytes + offset;
        offset += desc[i].max_bytes;
    }
    return TEMPO_OK;
}
void tempo__slots_copy(tempo_slot_t *dst, const tempo_slot_t *src, uint32_t n)
{
    for (uint32_t i = 0; i < n; i++) {
        dst[i].generation = src[i].generation;
        dst[i].len = src[i].len;
        dst[i].scalar = src[i].scalar;
        if (src[i].len) memcpy(dst[i].bytes, src[i].bytes, src[i].len);
    }
}

static bool version(uint32_t abi, uint32_t size, size_t expected)
{
    return abi == TEMPO_ABI_V2 && size == expected;
}

static int check_caps(tempo_runtime_t *r, uint32_t id, const tempo_capabilities_v2_t *caps)
{
    const tempo_adapter_t *a = &r->parts[id].adapter;
    uint64_t f = caps->features;
    const char *missing = NULL;
    if (!version(caps->abi_version, caps->struct_size, sizeof(*caps)))
        return tempo__runtime_fail(r, TEMPO_ERR_UNSUPPORTED, "participant '%s': capability ABI mismatch", r->plan->parts[id].name);
    if ((f & TEMPO_FEATURE_BOUNDARY_EVENTS) && !a->boundary) missing = "boundary";
    if ((f & TEMPO_FEATURE_PERIODIC) && !a->activate) missing = "activate";
    if ((f & TEMPO_FEATURE_EVENT_DIRECTOR) && (!a->peek_event || !a->progress_event)) missing = "peek/progress event director";
    if ((f & TEMPO_FEATURE_EVENT) && !a->event && !(f & TEMPO_FEATURE_EVENT_DIRECTOR)) missing = "event";
    if ((f & TEMPO_FEATURE_VARIABLE_STEP) && !a->advance) missing = "advance";
    if ((f & TEMPO_FEATURE_EVALUATE) && !a->evaluate) missing = "evaluate";
    if ((f & TEMPO_FEATURE_KNOWN_ACTIVITY) && !a->next_activity) missing = "next_activity";
    if ((f & TEMPO_FEATURE_OUTPUT_BOUND) && !a->output_bound) missing = "output_bound";
    if ((f & TEMPO_FEATURE_RESET) && !a->reset) missing = "reset";
    if ((f & TEMPO_FEATURE_RESTORE_COMPLETE) &&
        (!a->save_state || !a->restore_state || !a->release_state)) missing = "save/restore/release_state";
    if (missing)
        return tempo__runtime_fail(r, TEMPO_ERR_UNSUPPORTED, "participant '%s': claimed capability requires %s callback", r->plan->parts[id].name, missing);
    if ((f & ~((UINT64_C(1) << 18) - 1)) || (f & TEMPO_FEATURE_SERIALIZE_STATE))
        return tempo__runtime_fail(r, TEMPO_ERR_UNSUPPORTED, "participant '%s': unknown capability or unavailable state serialization profile", r->plan->parts[id].name);
    if (a->advance && !(f & TEMPO_FEATURE_VARIABLE_STEP) && !caps->fixed_step)
        return tempo__runtime_fail(r, TEMPO_ERR_CONFIG, "participant '%s': advance callback needs a declared step contract", r->plan->parts[id].name);
    if ((f & TEMPO_FEATURE_VARIABLE_STEP) && caps->fixed_step)
        return tempo__runtime_fail(r, TEMPO_ERR_CONFIG, "participant '%s': conflicting fixed and variable step contracts", r->plan->parts[id].name);
    if ((f & TEMPO_FEATURE_REGISTERED_WORK) && !(f & (TEMPO_FEATURE_EVENT | TEMPO_FEATURE_PERIODIC)))
        return tempo__runtime_fail(r, TEMPO_ERR_UNSUPPORTED, "participant '%s': registered work requires event reactions or periodic activations", r->plan->parts[id].name);
    if (caps->resolution == 0 || caps->phase == TEMPO_TIME_NEVER || caps->period == TEMPO_TIME_NEVER ||
        (caps->period && caps->phase >= caps->period))
        return tempo__runtime_fail(r, TEMPO_ERR_CONFIG, "participant '%s': invalid resolution/period/phase", r->plan->parts[id].name);
    return TEMPO_OK;
}

tempo_runtime_t *tempo_runtime_new(const tempo_plan_t *plan, const tempo_runtime_config_t *cfg)
{
    tempo_runtime_t *r;
    if (!plan || !cfg || !version(cfg->abi_version, cfg->struct_size, sizeof(*cfg)) ||
        cfg->end == TEMPO_TIME_NEVER || cfg->end != plan->end_time || cfg->start >= cfg->end ||
        !cfg->work_budget || !cfg->max_microsteps || !cfg->max_payload || !cfg->max_pending)
        return NULL;
    r = calloc(1, sizeof(*r));
    if (!r) return NULL;
    tempo__runtime_host_init(r);
    r->plan = plan; r->cfg = *cfg; r->execution_limit = cfg->end; r->latest_reaction = TEMPO_TIME_NEVER; r->epoch = 1;
    r->composition_height=1;
    r->active = TEMPO_ID_ANY;
    tempo__dq_init(&r->queue, NULL);
    r->parts = calloc(plan->n_parts, sizeof(*r->parts));
    if (plan->n_parts && !r->parts) goto fail;
    if (cfg->diagnostic_capacity) {
        r->observations = calloc(cfg->diagnostic_capacity, sizeof(*r->observations));
        if (!r->observations) goto fail;
    }
    for (uint32_t i = 0; i < plan->n_parts; i++) {
        tempo_runtime_part_t *p = &r->parts[i];
        const plan_participant_t *pp = &plan->parts[i];
        p->boundary_ready = TEMPO_TIME_NEVER;
        p->ctx = (tempo_adapter_context_t){ TEMPO_V2_INIT(tempo_adapter_context_t),
            .participant_id = i, .n_inputs = pp->n_inputs, .n_outputs = pp->n_outputs,
            .name = pp->name, .host = r, .start = tempo_tag(cfg->start, 0),
            .input_desc = pp->n_inputs ? plan->inputs + pp->input_base : NULL,
            .output_desc = pp->n_outputs ? plan->outputs + pp->output_base : NULL };
        if (tempo__slots_new(p->ctx.input_desc, pp->n_inputs, &p->inputs, &p->input_bytes) < 0 ||
            tempo__slots_new(p->ctx.output_desc, pp->n_outputs, &p->outputs, &p->output_bytes) < 0) goto fail;
        p->provenance = calloc(pp->n_inputs, sizeof(*p->provenance));
        if (pp->n_inputs && !p->provenance) goto fail;
        p->ctx.inputs = p->inputs; p->ctx.outputs = p->outputs;
        p->ctx.input_provenance = p->provenance;
        p->clocks.reached.reached = p->clocks.speculative = p->clocks.committed = tempo_tag(cfg->start, 0);
        for (uint32_t j = 0; j < plan->n_parts; j++)
            if (strcmp(plan->parts[j].name, pp->name) < 0) p->stable_id++;
    }
    return r;
fail:
    tempo_runtime_free(r);
    return NULL;
}

void tempo__runtime_clear_queue(tempo_runtime_t *r)
{
    for (uint32_t i = 0; i < r->queue.n; i++) free(r->queue.items[i].record);
    tempo__dq_clear(&r->queue);
}
void tempo__runtime_clear_effects(tempo_runtime_t *r)
{
    for (uint32_t i = 0; i < r->n_effects; i++) free(r->effects[i]);
    r->n_effects = 0;
}
void tempo_runtime_free(tempo_runtime_t *r)
{
    if (!r) return;
    while (r->trial) tempo_trial_discard(r->trial);
    tempo__scope_release_all(r);
    tempo__ingress_clear(r);
    tempo__results_clear(r);
    if ((r->policy_created || r->policy_state) && r->policy.destroy) r->policy.destroy(r->policy_state);
    while (r->trial) tempo_trial_discard(r->trial);
    tempo__speculation_free(r);
    tempo__runtime_release_checkpoints(r);
    tempo__runtime_coordination_free(r);
    tempo__periodic_free(r);
    tempo__runtime_clear_effects(r);
    tempo__runtime_clear_queue(r);
    tempo__dq_free(&r->queue);
    for (uint32_t i = 0; i < r->n_committed; i++) free(r->committed[i]);
    for (uint32_t i = 0; i < r->n_seeds; i++) free(r->seeds[i]);
    if (r->parts) for (uint32_t i = 0; i < r->plan->n_parts; i++) {
        tempo_runtime_part_t *p = &r->parts[i];
        if (p->bound && p->adapter.destroy) p->adapter.destroy(p->self);
        free(p->inputs); free(p->input_bytes); free(p->outputs); free(p->output_bytes); free(p->provenance);
    }
    free(r->event_route_offsets); free(r->event_routes); free(r->effect_targets); free(r->effect_connection_owners);
    free(r->parts); free(r->effects); free(r->committed); free(r->seeds); free(r->observations); free(r);
}

int tempo_runtime_bind(tempo_runtime_t *r, uint32_t id, const tempo_adapter_t *a, void *self)
{
    if (!r || !a || id >= r->plan->n_parts) return TEMPO_ERR_INVALID_ARG;
    if (r->failure) return r->failure;
    if (r->started || r->initializing || r->parts[id].bound) return TEMPO_ERR_STATE;
    if (!version(a->abi_version, a->struct_size, sizeof(*a)))
        return tempo__runtime_fail(r, TEMPO_ERR_UNSUPPORTED, "participant '%s': adapter ABI mismatch", r->plan->parts[id].name);
    r->parts[id].adapter = *a;
    int rc = check_caps(r, id, &a->capabilities);
    if (rc < 0) return rc; /* Ownership has not transferred. */
    r->parts[id].caps = a->capabilities;
    r->parts[id].self = self;
    r->parts[id].bound = true;
    if (a->capabilities.features&TEMPO_FEATURE_EVENT_DIRECTOR) r->n_event_directors++;
    return TEMPO_OK;
}

int tempo__runtime_validate_outputs(tempo_runtime_t *r, uint32_t id)
{
    tempo_runtime_part_t *p = &r->parts[id];
    size_t offset = 0;
    for (uint32_t i = 0; i < p->ctx.n_outputs; i++) {
        const tempo_port_desc_t *d = &p->ctx.output_desc[i];
        const tempo_slot_t *v = &p->outputs[i];
        bool invalid = (d->type == TEMPO_TYPE_FLOAT64 && !isfinite(v->scalar.f64)) ||
                       (d->type == TEMPO_TYPE_FLOAT32 && !isfinite(v->scalar.f32));
        if (d->type == TEMPO_TYPE_BYTES) {
            invalid |= v->len > d->max_bytes || v->capacity != d->max_bytes || v->bytes != p->output_bytes + offset;
            offset += d->max_bytes;
        }
        if (invalid) return tempo__runtime_fail(r, TEMPO_ERR_PARTICIPANT, "participant '%s' output '%s': nonfinite value or malformed payload", p->ctx.name, d->name);
    }
    return TEMPO_OK;
}

static int requirements(tempo_runtime_t *r, const void *configuration)
{
    tempo_policy_requirements_t req = { TEMPO_V2_INIT(tempo_policy_requirements_t) };
    int rc = r->policy.describe_requirements(configuration, &req);
    if (rc != TEMPO_OK) return tempo__runtime_fail(r, rc, "policy '%s': invalid configuration", r->policy.name);
    if (!version(req.abi_version, req.struct_size, sizeof(req)))
        return tempo__runtime_fail(r, TEMPO_ERR_UNSUPPORTED, "policy '%s': requirements ABI mismatch", r->policy.name);
    for (uint32_t i = 0; i < r->plan->n_parts; i++) {
        if (!r->parts[i].bound) return tempo__runtime_fail(r, TEMPO_ERR_NOT_BOUND, "policy '%s': participant '%s' is not bound", r->policy.name, r->plan->parts[i].name);
        uint64_t missing = req.participant_features & ~r->parts[i].caps.features;
        if (missing) {
            static const char *const names[] = { "EVENT", "REGISTERED_WORK", "PRE_EVENT",
                "VARIABLE_STEP", "CONSTANT_INPUT", "EARLY_RETURN", "EVALUATE",
                "RESTORE_COMPLETE", "SERIALIZE_STATE", "REPLAYABLE", "STAGED_EFFECTS",
                "RESET", "OUTPUT_BOUND", "KNOWN_ACTIVITY", "PERIODIC", "BOUNDARY_EVENTS", "EVENT_DIRECTOR", "MODEL_RESULTS" };
            uint32_t first = 0;
            while (first < 18 && !(missing & (UINT64_C(1) << first))) first++;
            return tempo__runtime_fail(r, TEMPO_ERR_UNSUPPORTED,
                "policy '%s': participant '%s' lacks required %s capability (missing mask 0x%llx)",
                r->policy.name, r->plan->parts[i].name, first < 18 ? names[first] : "unknown",
                (unsigned long long)missing);
        }
    }
    for (uint32_t i = 0; i < r->plan->n_routes; i++) {
        const tempo_connection_config_t *cfg = &r->plan->exchange[i];
        if (!(req.communication_kinds & (1u << cfg->kind)))
            return tempo__runtime_fail(r, TEMPO_ERR_UNSUPPORTED, "policy '%s': connection %u uses incompatible communication kind %u (legacy requires explicit migration)", r->policy.name, i, cfg->kind);
    }
    return TEMPO_OK;
}

int tempo_runtime_start(tempo_runtime_t *r, const tempo_policy_t *policy, const void *configuration)
{
    int rc;
    if (!r || !policy) return TEMPO_ERR_INVALID_ARG;
    if (r->failure) return r->failure;
    if (r->started || r->initializing) return TEMPO_ERR_STATE;
    if (!version(policy->abi_version, policy->struct_size, sizeof(*policy)) ||
        !policy->name || !policy->describe_requirements || !policy->validate ||
        !policy->create || !policy->progress || !policy->reset || !policy->destroy)
        return tempo__runtime_fail(r, TEMPO_ERR_UNSUPPORTED, "policy ABI or lifecycle incomplete");
    if (strcmp(r->plan->policy, policy->name) && strcmp(r->plan->policy, "external"))
        return tempo__runtime_fail(r, TEMPO_ERR_CONFIG, "compiled policy '%s' differs from selected policy '%s'", r->plan->policy, policy->name);
    if ((policy->save_state || policy->restore_state || policy->release_state) &&
        (!policy->save_state || !policy->restore_state || !policy->release_state))
        return tempo__runtime_fail(r,TEMPO_ERR_UNSUPPORTED,"policy '%s': incomplete save/restore/release lifecycle",policy->name);
    r->policy = *policy;
    rc = requirements(r, configuration);
    if (rc < 0) return rc;
    if ((rc=tempo__event_tree_compile(r))<0) return rc;
    r->initializing = true;
    for (uint32_t i = 0; i < r->plan->n_parts; i++) {
        tempo_runtime_part_t *p = &r->parts[i];
        r->active = i; r->callback_tag = tempo_tag(r->cfg.start, 0); r->in_callback = true;
        rc = p->adapter.initialize ? p->adapter.initialize(p->self, &p->ctx, &p->caps) : TEMPO_OK;
        r->in_callback = false;
        if (rc != TEMPO_OK || r->failure) return tempo__runtime_fail(r, rc, "participant '%s' initialization failed", p->ctx.name);
        if (p->caps.features & ~p->adapter.capabilities.features)
            return tempo__runtime_fail(r, TEMPO_ERR_PARTICIPANT, "participant '%s' expanded capabilities during initialization", p->ctx.name);
        rc = check_caps(r, i, &p->caps);
        if (rc < 0) return rc;
        p->initialized = true;
        rc = tempo__runtime_validate_outputs(r, i);
        if (rc < 0) return rc;
        rc = tempo__runtime_publish_effects(r);
        if (rc < 0) return rc;
    }
    r->initializing = false; r->active = TEMPO_ID_ANY;
    if ((rc = requirements(r, configuration)) < 0) return rc;
    if ((rc = r->policy.validate(r, configuration)) != TEMPO_OK) return tempo__runtime_fail(r, rc, "policy '%s': validation failed", r->policy.name);
    if ((rc = r->policy.create(r, configuration, &r->policy_state)) != TEMPO_OK)
        return tempo__runtime_fail(r, rc, "policy '%s': creation failed", r->policy.name);
    r->policy_created = true;
    for(uint32_t i=0;i<r->plan->n_parts;i++)
        if((r->parts[i].caps.features&TEMPO_FEATURE_MODEL_RESULTS) && !r->results_enabled)
            return tempo__runtime_fail(r,TEMPO_ERR_UNSUPPORTED,"policy '%s': participant '%s' requires MODEL_RESULTS publication support",r->policy.name,r->parts[i].ctx.name);
    r->started = true;
    return TEMPO_OK;
}

int tempo_runtime_progress_budget(tempo_runtime_t *r,uint32_t budget)
{
    int rc;
    if (!r || !budget) return TEMPO_ERR_INVALID_ARG;
    if (r->failure) return r->failure;
    if (!r->started || r->in_callback) return TEMPO_ERR_STATE;
    if (r->ingress_dirty) return TEMPO_WAITING;
    if (r->finished) return TEMPO_COMPLETE;
    rc = r->policy.progress(r->policy_state, budget);
    if (r->failure) return r->failure;
    if (rc < 0) return tempo__runtime_fail(r, rc, "policy '%s' failed", r->policy.name);
    if (rc > TEMPO_COMPLETE) return tempo__runtime_fail(r, TEMPO_ERR_STATE, "policy '%s' returned invalid progress code", r->policy.name);
    if (rc == TEMPO_COMPLETE) r->finished = true;
    return rc;
}
int tempo_runtime_progress(tempo_runtime_t *r)
{ return r?tempo_runtime_progress_budget(r,r->cfg.work_budget):TEMPO_ERR_INVALID_ARG; }
int tempo_runtime_run(tempo_runtime_t *r)
{
    int rc;
    do { rc = tempo_runtime_progress(r); } while (rc == TEMPO_PROGRESSED);
    return rc;
}

const char *tempo_runtime_error(const tempo_runtime_t *r) { return r ? r->error : "invalid runtime"; }
const tempo_plan_t *tempo_runtime_plan(const tempo_runtime_t *r) { return r ? r->plan : NULL; }
tempo_runtime_config_t tempo_runtime_configuration(const tempo_runtime_t *r)
{
    tempo_runtime_config_t zero = {0}; return r ? r->cfg : zero;
}
int tempo_runtime_capabilities(const tempo_runtime_t *r, uint32_t id, tempo_capabilities_v2_t *out)
{
    if (!r || !out || id >= r->plan->n_parts) return TEMPO_ERR_INVALID_ARG;
    *out = r->parts[id].caps; return TEMPO_OK;
}
int tempo_runtime_clocks(const tempo_runtime_t *r, uint32_t id, tempo_progress_state_t *out)
{
    if (!r || !out || id >= r->plan->n_parts) return TEMPO_ERR_INVALID_ARG;
    *out = r->parts[id].clocks; return TEMPO_OK;
}
int tempo_runtime_value(const tempo_runtime_t *r, uint32_t id, tempo_port_dir_t dir, uint32_t local, tempo_payload_t *out)
{
    tempo_port_desc_t d;
    if (!r || !out || tempo_plan_local_port(r->plan, id, dir, local, &d) < 0) return TEMPO_ERR_INVALID_ARG;
    const tempo_slot_t *v = dir == TEMPO_PORT_INPUT ? &r->parts[id].inputs[local] : &r->parts[id].outputs[local];
    *out = (tempo_payload_t){ .type = d.type, .size = v->len, .bytes = v->bytes };
    memcpy(&out->scalar, &v->scalar, sizeof(out->scalar));
    return TEMPO_OK;
}
void tempo_runtime_observe(tempo_runtime_t *r, const tempo_observation_t *o)
{
    if (!r || !o || !r->cfg.diagnostic_capacity) return;
    if (r->n_observations == r->cfg.diagnostic_capacity) { r->stats.diagnostic_dropped++; return; }
    r->observations[r->n_observations++] = *o;
}
int tempo_runtime_semantic_id(const tempo_runtime_t *r, uint32_t id, uint32_t *out)
{
    if (!r || !out || id>=r->plan->n_parts) return TEMPO_ERR_INVALID_ARG;
    *out=r->parts[id].stable_id;
    return TEMPO_OK;
}
const tempo_observation_t *tempo_runtime_observations(const tempo_runtime_t *r, size_t *count)
{
    if (count) *count = r ? r->n_observations : 0;
    return r ? r->observations : NULL;
}
tempo_runtime_stats_t tempo_runtime_statistics(const tempo_runtime_t *r)
{
    tempo_runtime_stats_t zero = {0}; return r ? r->stats : zero;
}
const tempo_message_t *tempo_runtime_committed_event(const tempo_runtime_t *r, size_t i)
{
    return r && i < tempo__scope_committed_count(r) ? r->committed[i] : NULL;
}
const tempo_message_t *tempo_runtime_last_execution_event(const tempo_runtime_t *r)
{ return r && r->n_committed ? r->committed[r->n_committed-1] : NULL; }
size_t tempo_runtime_committed_count(const tempo_runtime_t *r) { return r ? tempo__scope_committed_count(r) : 0; }

int tempo_runtime_set_limit(tempo_runtime_t *r, tempo_time_t limit)
{
    if (!r || limit < r->cfg.start || limit > r->cfg.end) return TEMPO_ERR_INVALID_ARG;
    if (r->failure) return r->failure;
    if (r->in_callback || r->initializing || r->trial) return TEMPO_ERR_STATE;
    for (uint32_t i=0; i<r->plan->n_parts; i++) {
        const tempo_runtime_part_t *p=&r->parts[i];
        if (p->grant_pending || tempo_tag_cmp(p->clocks.reached.reached,tempo_tag(limit,0))>0 ||
            tempo_tag_cmp(p->clocks.committed,tempo_tag(limit,0))>0) return TEMPO_ERR_STATE;
    }
    /* A closed reaction at (limit,0) is already beyond a pre-event ceiling. */
    if (r->latest_reaction != TEMPO_TIME_NEVER && r->latest_reaction>=limit) return TEMPO_ERR_STATE;
    r->execution_limit=limit;
    return TEMPO_OK;
}
tempo_time_t tempo_runtime_limit(const tempo_runtime_t *r)
{
    return r ? r->execution_limit : TEMPO_TIME_NEVER;
}
bool tempo_runtime_at_limit(const tempo_runtime_t *r)
{
    if (!r || !r->started || r->failure || r->in_callback || r->trial || r->ingress_dirty) return false;
    const tempo_message_t *m=tempo_runtime_peek(r);
    if (m && m->receive.time<r->execution_limit) return false;
    for (uint32_t i=0; i<r->plan->n_parts; i++) {
        const tempo_runtime_part_t *p=&r->parts[i];
        if (p->grant_pending || (p->adapter.advance && !p->permanent_finished &&
            p->clocks.reached.reached.time<r->execution_limit)) return false;
    }
    return true;
}

int tempo_runtime_set_epoch(tempo_runtime_t *r,uint64_t epoch)
{
    if (!r || !epoch) return TEMPO_ERR_INVALID_ARG;
    if (r->failure) return r->failure;
    if (epoch==r->epoch) return TEMPO_OK;
    if (r->started || r->initializing || r->in_callback || r->coordinated || r->queue.n || r->n_seeds || r->n_effects)
        return TEMPO_ERR_STATE;
    r->epoch=epoch; return TEMPO_OK;
}
