/* Registry metadata is used only to enforce ownership/depth. Child execution
 * and state access go through public runtime/director services. */
#include "../runtime/runtime_internal.h"
#include "tempo/composition.h"
#include <stdio.h>
typedef struct {
    tempo_runtime_t *child,*parent;
    const tempo_adapter_context_t *context;
    tempo_boundary_map_t *inputs,*outputs;
    uint32_t n_inputs,n_outputs,budget;
    tempo_time_t time;
} composite;
typedef struct { tempo_scope_t *scope; tempo_time_t time; } composite_state;
static int copy_outputs(composite *c)
{
    for (uint32_t i=0;i<c->n_outputs;i++) {
        const tempo_boundary_map_t *map=&c->outputs[i]; tempo_payload_t value;
        int rc=tempo_runtime_value(c->child,map->child_participant,TEMPO_PORT_OUTPUT,map->child_port,&value);
        if (rc<0) return rc;
        tempo_slot_t *slot=&c->context->outputs[map->parent_port];
        if (value.size>slot->capacity) return TEMPO_ERR_OVERFLOW;
        memcpy(&slot->scalar,&value.scalar,sizeof(slot->scalar)); slot->len=value.size;
        if (value.size) memcpy(slot->bytes,value.bytes,value.size);
    }
    return TEMPO_OK;
}
static int initialize(void *self,const tempo_adapter_context_t *ctx,tempo_capabilities_v2_t *caps)
{
    composite *c=self; c->context=ctx; c->time=ctx->start.time; return copy_outputs(c);
}
static int child_error(composite *c,int status)
{
    char message[512]; snprintf(message,sizeof(message),"composite '%s': child director: %s",
        c->context?c->context->name:"uninitialized",tempo_runtime_error(c->child));
    return tempo_runtime_fail(c->parent,status,message);
}
static int advance(void *self,const tempo_time_grant_t *g,tempo_step_result_t *out)
{
    composite *c=self; int rc=tempo_runtime_set_limit(c->child,g->allowed.time); if (rc<0) return child_error(c,rc);
    for (uint32_t i=0;i<c->n_inputs;i++) {
        const tempo_boundary_map_t *map=&c->inputs[i]; const tempo_slot_t *slot=&c->context->inputs[map->parent_port];
        tempo_payload_t value={.type=c->context->input_desc[map->parent_port].type,
            .size=slot->len,.bytes=slot->len?slot->bytes:NULL};
        memcpy(&value.scalar,&slot->scalar,sizeof(value.scalar));
        tempo_sample_provenance_t provenance=c->context->input_provenance[map->parent_port];
        if (!provenance.valid) return tempo_runtime_fail(c->parent,TEMPO_ERR_CONFIG,"composite sampled input lacks an explicit held interval");
        provenance.interval_start=c->time; provenance.interval_end=g->allowed.time;
        rc=tempo_runtime_bind_sample(c->child,map->child_participant,map->child_port,&value,&provenance);
        if (rc<0) return child_error(c,rc);
    }
    for (uint32_t calls=0;calls<c->budget;calls++) {
        rc=tempo_runtime_progress(c->child);
        if (rc<0) return child_error(c,rc);
        if (tempo_runtime_at_limit(c->child)) {
            c->time=g->allowed.time; rc=copy_outputs(c); if (rc<0) return rc;
            *out=(tempo_step_result_t){.request_id=g->request_id,.reached=g->allowed,
                .phase=TEMPO_PRE_EVENT,.reason=TEMPO_TARGET_REACHED}; return TEMPO_OK;
        }
        if (rc!=TEMPO_PROGRESSED) return tempo_runtime_fail(c->parent,TEMPO_ERR_STATE,"composite child director stopped before the authorized boundary");
    }
    return tempo_runtime_fail(c->parent,TEMPO_ERR_STATE,"composite child director exceeded bounded progress budget");
}
static int save(void *self,void **token,size_t *bytes)
{
    composite *c=self; composite_state *s=calloc(1,sizeof(*s)); if (!s) return TEMPO_ERR_NO_MEMORY;
    uint64_t before=tempo_runtime_statistics(c->child).state_bytes;
    int rc=tempo_scope_begin(c->child,&s->scope); if (rc<0) { free(s); return rc; }
    s->time=c->time; *token=s;
    uint64_t retained=tempo_runtime_statistics(c->child).state_bytes-before;
    if (retained>SIZE_MAX-sizeof(*s)) { tempo_scope_discard(s->scope); free(s); *token=NULL; return TEMPO_ERR_OVERFLOW; }
    *bytes=sizeof(*s)+(size_t)retained; return TEMPO_OK;
}
static int restore(void *self,const void *token)
{
    composite *c=self; const composite_state *s=token;
    int rc=tempo_scope_rewind(s->scope); if (rc==TEMPO_OK) c->time=s->time; return rc;
}
static void release(void *self,void *token)
{
    composite_state *s=token;
    /* Failure cleanup may leave an interrupted child trial. */
    if (tempo_scope_accept(s->scope)<0) tempo_scope_discard(s->scope);
    free(s);
}
static int reset(void *self)
{
    composite *c=self; int rc=tempo_runtime_reset(c->child); if (rc<0) return rc;
    c->time=c->context->start.time; return copy_outputs(c);
}
static void destroy(void *self)
{
    composite *c=self; tempo_runtime_free(c->child); free(c->inputs); free(c->outputs); free(c);
}
static int mapping(tempo_runtime_t *parent,uint32_t id,tempo_runtime_t *child,
                   const tempo_boundary_map_t *maps,uint32_t count,tempo_port_dir_t direction)
{
    uint32_t ports=direction==TEMPO_PORT_INPUT?tempo_plan_n_inputs(parent->plan,id):tempo_plan_n_outputs(parent->plan,id);
    if ((count && !maps) || (direction==TEMPO_PORT_OUTPUT && count!=ports)) return TEMPO_ERR_CONFIG;
    for (uint32_t i=0;i<count;i++) {
        tempo_port_desc_t p,q; const tempo_boundary_map_t *m=&maps[i];
        if (tempo_plan_local_port(parent->plan,id,direction,m->parent_port,&p)<0 ||
            tempo_plan_local_port(child->plan,m->child_participant,direction,m->child_port,&q)<0) return TEMPO_ERR_CONFIG;
        if (p.type!=q.type || (p.type==TEMPO_TYPE_BYTES &&
            (direction==TEMPO_PORT_INPUT ? p.max_bytes>q.max_bytes : q.max_bytes>p.max_bytes))) return TEMPO_ERR_TYPE_MISMATCH;
        if (direction==TEMPO_PORT_INPUT && child->plan->input_writer[q.global_index]!=TEMPO_ID_ANY) return TEMPO_ERR_CONFIG;
        for (uint32_t j=0;j<i;j++) {
            if (direction==TEMPO_PORT_OUTPUT && maps[j].parent_port==m->parent_port) return TEMPO_ERR_CONFIG;
            if (direction==TEMPO_PORT_INPUT && maps[j].child_participant==m->child_participant && maps[j].child_port==m->child_port) return TEMPO_ERR_CONFIG;
        }
    }
    for (uint32_t port=0;port<ports;port++) {
        bool found=false; for (uint32_t i=0;i<count;i++) found|=maps[i].parent_port==port;
        if (!found) return TEMPO_ERR_CONFIG;
    }
    return TEMPO_OK;
}
int tempo_composite_bind(tempo_runtime_t *parent,uint32_t id,tempo_runtime_t *child,const tempo_composite_config_t *cfg)
{
    if (!parent || !child || !cfg || id>=parent->plan->n_parts || cfg->abi_version!=TEMPO_ABI_V2 ||
        cfg->struct_size!=sizeof(*cfg) || !cfg->max_progress_calls) return TEMPO_ERR_INVALID_ARG;
    if (parent->started || child->composition_parent || !child->started || child->scope || child->trial || child->failure ||
        parent->parts[id].bound || parent==child) return TEMPO_ERR_STATE;
    if (parent->cfg.start!=child->cfg.start || parent->cfg.end!=child->cfg.end) return TEMPO_ERR_CONFIG;
    uint32_t depth=1;
    for (tempo_runtime_t *p=parent;p;p=p->composition_parent) { if (p==child) return TEMPO_ERR_CONFIG; if (p!=parent) depth++; }
    if (depth+child->composition_height>64) return TEMPO_ERR_OVERFLOW;
    if (child->coordinated || child->periodic || child->hybrid || tempo_runtime_peek(child))
        return tempo__runtime_fail(parent,TEMPO_ERR_UNSUPPORTED,"composite '%s': sampled profile requires a local numerical child without pending exact work",parent->parts[id].ctx.name);
    uint64_t features=TEMPO_FEATURE_VARIABLE_STEP|TEMPO_FEATURE_PRE_EVENT|TEMPO_FEATURE_CONSTANT_INPUT|TEMPO_FEATURE_STAGED_EFFECTS|TEMPO_FEATURE_RESET|TEMPO_FEATURE_RESTORE_COMPLETE;
    if (!child->policy.save_state) features&=~TEMPO_FEATURE_RESTORE_COMPLETE;
    tempo_time_t resolution=1;
    for (uint32_t i=0;i<child->plan->n_parts;i++) {
        tempo_capabilities_v2_t caps; tempo_progress_state_t clocks;
        tempo_runtime_capabilities(child,i,&caps); tempo_runtime_clocks(child,i,&clocks);
        uint64_t need=TEMPO_FEATURE_VARIABLE_STEP|TEMPO_FEATURE_PRE_EVENT|TEMPO_FEATURE_CONSTANT_INPUT|TEMPO_FEATURE_STAGED_EFFECTS;
        if ((caps.features&need)!=need || caps.period || caps.fixed_step || child->parts[i].commit_serial ||
            clocks.reached.reached.time!=child->cfg.start || clocks.reached.reached.microstep)
            return tempo__runtime_fail(parent,TEMPO_ERR_UNSUPPORTED,"composite '%s': child '%s' requires initial variable pre-event constant-input staged execution",parent->parts[id].ctx.name,tempo_plan_participant_name(child->plan,i));
        features&=caps.features | ~(TEMPO_FEATURE_RESET|TEMPO_FEATURE_RESTORE_COMPLETE);
        tempo_time_t a=resolution,b=caps.resolution; while (b) { tempo_time_t rem=a%b; a=b; b=rem; }
        tempo_time_t factor=caps.resolution/a;
        if (resolution>(TEMPO_TIME_NEVER-1)/factor) return TEMPO_ERR_OVERFLOW;
        resolution*=factor;
    }
    int rc=mapping(parent,id,child,cfg->inputs,cfg->n_inputs,TEMPO_PORT_INPUT);
    if (rc==TEMPO_OK) rc=mapping(parent,id,child,cfg->outputs,cfg->n_outputs,TEMPO_PORT_OUTPUT);
    if (rc<0) return tempo__runtime_fail(parent,rc,"composite '%s': invalid/ambiguous boundary mapping or incompatible type",parent->parts[id].ctx.name);
    composite *c=calloc(1,sizeof(*c)); if (!c) return TEMPO_ERR_NO_MEMORY;
    c->inputs=calloc(cfg->n_inputs?cfg->n_inputs:1,sizeof(*c->inputs));
    c->outputs=calloc(cfg->n_outputs?cfg->n_outputs:1,sizeof(*c->outputs));
    if (!c->inputs || !c->outputs) { free(c->inputs); free(c->outputs); free(c); return TEMPO_ERR_NO_MEMORY; }
    if (cfg->n_inputs) memcpy(c->inputs,cfg->inputs,cfg->n_inputs*sizeof(*c->inputs));
    if (cfg->n_outputs) memcpy(c->outputs,cfg->outputs,cfg->n_outputs*sizeof(*c->outputs));
    c->child=child; c->parent=parent; c->n_inputs=cfg->n_inputs; c->n_outputs=cfg->n_outputs; c->budget=cfg->max_progress_calls;
    tempo_adapter_t adapter={TEMPO_V2_INIT(tempo_adapter_t),.name="composite",
        .capabilities={TEMPO_V2_INIT(tempo_capabilities_v2_t),.features=features,.resolution=resolution},
        .initialize=initialize,.advance=advance,.save_state=save,.restore_state=restore,.release_state=release,.reset=reset,.destroy=destroy};
    rc=tempo_runtime_bind(parent,id,&adapter,c);
    if (rc<0) { free(c->inputs); free(c->outputs); free(c); return rc; }
    child->composition_parent=parent;
    uint32_t height=child->composition_height+1;
    for (tempo_runtime_t *p=parent;p;p=p->composition_parent) { if (p->composition_height<height) p->composition_height=height; height++; }
    return TEMPO_OK;
}
