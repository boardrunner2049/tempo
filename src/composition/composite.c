/* Registry metadata is used only to enforce ownership/depth. Child execution
 * and state access go through public runtime/director services. */
#include "../runtime/runtime_internal.h"
#include "tempo/composition.h"
#include <stdio.h>
typedef struct {
    tempo_runtime_t *child,*parent;
    const tempo_adapter_context_t *context;
    tempo_boundary_map_t *inputs,*outputs;
    tempo_communication_kind_t *input_kinds;
    uint32_t n_inputs,n_outputs,budget;
    bool hybrid;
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
        if (c->hybrid && c->input_kinds[i]!=TEMPO_COMM_SAMPLED) continue;
        const tempo_boundary_map_t *map=&c->inputs[i]; const tempo_slot_t *slot=&c->context->inputs[map->parent_port];
        tempo_payload_t value={.type=c->context->input_desc[map->parent_port].type,
            .size=slot->len,.bytes=slot->len?slot->bytes:NULL};
        memcpy(&value.scalar,&slot->scalar,sizeof(value.scalar));
        tempo_sample_provenance_t provenance=c->context->input_provenance[map->parent_port];
        if (!provenance.valid) return tempo_runtime_fail(c->parent,TEMPO_ERR_CONFIG,"composite sampled input lacks an explicit held interval");
        if (provenance.interval_start>c->time || provenance.interval_end<g->allowed.time)
            return tempo_runtime_fail(c->parent,TEMPO_ERR_CONFIG,"composite sampled input does not cover the authorized interval");
        provenance.interval_start=c->time; provenance.interval_end=g->allowed.time;
        rc=tempo_runtime_bind_sample(c->child,map->child_participant,map->child_port,&value,&provenance);
        if (rc<0) return child_error(c,rc);
    }
    for (uint32_t calls=0;calls<c->budget;calls++) {
        rc=tempo_runtime_progress(c->child);
        if (rc<0) return child_error(c,rc);
        bool reached=tempo_runtime_at_limit(c->child) && !tempo_runtime_trial(c->child);
        if (reached && c->hybrid) for (uint32_t i=0;i<tempo_plan_n_participants(tempo_runtime_plan(c->child));i++) {
            tempo_progress_state_t clocks; int status=tempo_runtime_clocks(c->child,i,&clocks); if (status<0) return status;
            if (clocks.reached.reached.time!=g->allowed.time) reached=false;
        }
        if (reached) {
            c->time=g->allowed.time; rc=copy_outputs(c); if (rc<0) return rc;
            *out=(tempo_step_result_t){.request_id=g->request_id,.reached=g->allowed,
                .phase=TEMPO_PRE_EVENT,.reason=TEMPO_TARGET_REACHED}; return TEMPO_OK;
        }
        if (c->hybrid && rc==TEMPO_WAITING) {
            const tempo_message_t *pending=tempo_runtime_peek(c->child);
            if (!pending || pending->receive.time>g->allowed.time) return TEMPO_ERR_STATE;
            c->time=pending->receive.time; rc=copy_outputs(c); if (rc<0) return rc;
            *out=(tempo_step_result_t){.request_id=g->request_id,.reached=tempo_tag(c->time,0),
                .phase=TEMPO_PRE_EVENT,.reason=TEMPO_EVENT}; return TEMPO_OK;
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
int tempo__composite_validate_restore(const void *token,const tempo_semantic_key_t *floor)
{ return tempo__scope_validate_rewind(((const composite_state *)token)->scope,floor); }
static int restore(void *self,const void *token)
{
    composite *c=self; const composite_state *s=token;
    int rc=tempo_scope_rewind(s->scope); if (rc==TEMPO_OK) c->time=s->time; return rc;
}
static void release(void *self,void *token)
{
    composite_state *s=token;
    /* Failure cleanup may leave an interrupted child trial. */
    if (tempo_scope_accept(s->scope)<0 && tempo_scope_discard(s->scope)<0)
        tempo__scope_abandon(s->scope);
    free(s);
}
static int reset(void *self)
{
    composite *c=self; int rc=tempo_runtime_reset(c->child); if (rc<0) return rc;
    c->time=c->context->start.time; return copy_outputs(c);
}
static void destroy(void *self)
{
    composite *c=self; tempo_runtime_free(c->child); free(c->inputs); free(c->outputs); free(c->input_kinds); free(c);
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
static int boundary(void *self,tempo_tag_t tag)
{
    composite *c=self;
    for (uint32_t i=0;i<tempo_plan_n_participants(tempo_runtime_plan(c->child));i++) {
        tempo_progress_state_t clocks; int rc=tempo_runtime_clocks(c->child,i,&clocks);
        if (rc<0 || clocks.reached.reached.time!=tag.time) return TEMPO_ERR_STATE;
        rc=tempo_runtime_probe_boundary(c->child,i); if (rc<0) return child_error(c,rc);
    }
    return TEMPO_OK;
}
static const tempo_message_t *peek_event(void *self) { return tempo_runtime_peek(((composite *)self)->child); }
static int progress_event(void *self,const tempo_message_t **completed)
{
    composite *c=self; *completed=NULL;
    const tempo_message_t *next=tempo_runtime_peek(c->child); if (!next) return TEMPO_COMPLETE;
    uint64_t expected=next->instance;
    int rc=tempo_runtime_set_limit(c->child,tempo_runtime_limit(c->parent)); if (rc<0) return child_error(c,rc);
    rc=c->hybrid ? tempo_runtime_dispatch_boundary(c->child,next->receive) : tempo_runtime_progress_budget(c->child,1);
    if (rc<0) return child_error(c,rc);
    if (rc!=TEMPO_PROGRESSED) return TEMPO_ERR_STATE;
    *completed=tempo_runtime_last_execution_event(c->child);
    if (!*completed || (*completed)->instance!=expected) return TEMPO_ERR_STATE;
    rc=copy_outputs(c); return rc<0?rc:TEMPO_PROGRESSED;
}
static int bind_profile(tempo_runtime_t *parent,uint32_t id,tempo_runtime_t *child,const tempo_composite_config_t *cfg,bool events,bool hybrid,const tempo_communication_kind_t *kinds)
{
    if (!parent || !child || !cfg || id>=parent->plan->n_parts || cfg->abi_version!=TEMPO_ABI_V2 ||
        cfg->struct_size!=sizeof(*cfg) || !cfg->max_progress_calls || (cfg->n_inputs && !cfg->inputs) ||
        (cfg->n_outputs && !cfg->outputs)) return TEMPO_ERR_INVALID_ARG;
    if (parent->started || child->composition_parent || !child->started || child->scope || child->trial || child->failure ||
        parent->parts[id].bound || parent==child) return TEMPO_ERR_STATE;
    if (parent->cfg.start!=child->cfg.start || parent->cfg.end!=child->cfg.end) return TEMPO_ERR_CONFIG;
    if(child->speculation || child->results_enabled)
        return tempo__runtime_fail(parent,TEMPO_ERR_UNSUPPORTED,"composite '%s': speculative/model-result child requires an unsupported commitment boundary",parent->parts[id].ctx.name);
    uint32_t depth=1;
    for (tempo_runtime_t *p=parent;p;p=p->composition_parent) { if (p==child) return TEMPO_ERR_CONFIG; if (p!=parent) depth++; }
    if (depth+child->composition_height>64) return TEMPO_ERR_OVERFLOW;
    if (child->coordinated || child->periodic || (child->hybrid!=hybrid) || (!events && tempo_runtime_peek(child)) || (events && child->initial_output_emitted))
        return tempo__runtime_fail(parent,TEMPO_ERR_UNSUPPORTED,hybrid?"hybrid composite '%s': requires a local hybrid director without initialize-time output emissions":events?"event composite '%s': requires a registered local director without initialize-time output emissions":"composite '%s': sampled profile requires a local numerical child without pending exact work",parent->parts[id].ctx.name);
    if (events && cfg->n_inputs!=tempo_plan_n_inputs(parent->plan,id))
        return tempo__runtime_fail(parent,TEMPO_ERR_UNSUPPORTED,"event composite requires one map per input");
    uint64_t features=TEMPO_FEATURE_VARIABLE_STEP|TEMPO_FEATURE_PRE_EVENT|TEMPO_FEATURE_CONSTANT_INPUT|TEMPO_FEATURE_STAGED_EFFECTS|TEMPO_FEATURE_RESET|TEMPO_FEATURE_RESTORE_COMPLETE;
    if (events) features=TEMPO_FEATURE_EVENT|TEMPO_FEATURE_REGISTERED_WORK|TEMPO_FEATURE_EVENT_DIRECTOR|TEMPO_FEATURE_RESET|TEMPO_FEATURE_RESTORE_COMPLETE|TEMPO_FEATURE_STAGED_EFFECTS;
    if (hybrid) features=TEMPO_FEATURE_EVENT|TEMPO_FEATURE_EVENT_DIRECTOR|TEMPO_FEATURE_VARIABLE_STEP|
        TEMPO_FEATURE_PRE_EVENT|TEMPO_FEATURE_EARLY_RETURN|TEMPO_FEATURE_BOUNDARY_EVENTS|
        TEMPO_FEATURE_RESET|TEMPO_FEATURE_RESTORE_COMPLETE|TEMPO_FEATURE_STAGED_EFFECTS;
    if (!child->policy.save_state) features&=~TEMPO_FEATURE_RESTORE_COMPLETE;
    tempo_time_t resolution=1;
    for (uint32_t i=0;i<child->plan->n_parts;i++) {
        tempo_capabilities_v2_t caps; tempo_progress_state_t clocks;
        tempo_runtime_capabilities(child,i,&caps); tempo_runtime_clocks(child,i,&clocks);
        uint64_t need=TEMPO_FEATURE_VARIABLE_STEP|TEMPO_FEATURE_PRE_EVENT|TEMPO_FEATURE_CONSTANT_INPUT|TEMPO_FEATURE_STAGED_EFFECTS;
        if (events) need=TEMPO_FEATURE_EVENT|TEMPO_FEATURE_REGISTERED_WORK;
        if (hybrid) need=TEMPO_FEATURE_RESTORE_COMPLETE|TEMPO_FEATURE_STAGED_EFFECTS|
            (child->parts[i].adapter.advance ? TEMPO_FEATURE_VARIABLE_STEP|TEMPO_FEATURE_PRE_EVENT|TEMPO_FEATURE_BOUNDARY_EVENTS : TEMPO_FEATURE_EVENT|TEMPO_FEATURE_REGISTERED_WORK);
        if ((events && !hybrid && child->parts[i].adapter.advance) || (caps.features&need)!=need || caps.period || caps.fixed_step || child->parts[i].commit_serial ||
            clocks.reached.reached.time!=child->cfg.start || clocks.reached.reached.microstep)
            return tempo__runtime_fail(parent,TEMPO_ERR_UNSUPPORTED,"composite '%s': child '%s' requires initial variable pre-event constant-input staged execution",parent->parts[id].ctx.name,tempo_plan_participant_name(child->plan,i));
        features&=caps.features | ~(TEMPO_FEATURE_RESET|TEMPO_FEATURE_RESTORE_COMPLETE|TEMPO_FEATURE_STAGED_EFFECTS);
        tempo_time_t a=resolution,b=caps.resolution; while (b) { tempo_time_t rem=a%b; a=b; b=rem; }
        tempo_time_t factor=caps.resolution/a;
        if (resolution>(TEMPO_TIME_NEVER-1)/factor) return TEMPO_ERR_OVERFLOW;
        resolution*=factor;
    }
    if (!(features&TEMPO_FEATURE_STAGED_EFFECTS)) features&=~TEMPO_FEATURE_RESTORE_COMPLETE;
    if (events) for (uint32_t i=0;i<cfg->n_inputs;i++) for (uint32_t j=0;j<i;j++)
        if (cfg->inputs[i].parent_port==cfg->inputs[j].parent_port) return TEMPO_ERR_CONFIG;
    int rc=mapping(parent,id,child,cfg->inputs,cfg->n_inputs,TEMPO_PORT_INPUT);
    if (rc==TEMPO_OK) rc=mapping(parent,id,child,cfg->outputs,cfg->n_outputs,TEMPO_PORT_OUTPUT);
    if (rc<0) return tempo__runtime_fail(parent,rc,"composite '%s': invalid/ambiguous boundary mapping or incompatible type",parent->parts[id].ctx.name);
    if (hybrid) for (uint32_t i=0;i<cfg->n_inputs;i++) {
        tempo_communication_kind_t kind=kinds?kinds[i]:TEMPO_COMM_EVENT;
        const tempo_boundary_map_t *map=&cfg->inputs[i];
        tempo_runtime_part_t *target=&child->parts[map->child_participant];
        uint64_t required=kind==TEMPO_COMM_SAMPLED?TEMPO_FEATURE_CONSTANT_INPUT:TEMPO_FEATURE_EVENT;
        if ((kind!=TEMPO_COMM_EVENT && kind!=TEMPO_COMM_SAMPLED) || !(target->caps.features&required))
            return tempo__runtime_fail(parent,TEMPO_ERR_UNSUPPORTED,"hybrid composite '%s' input %u: child '%s' lacks declared event/constant-input contract",parent->parts[id].ctx.name,map->parent_port,target->ctx.name);
        tempo_port_desc_t port; tempo_plan_local_port(parent->plan,id,TEMPO_PORT_INPUT,map->parent_port,&port);
        uint32_t writer=parent->plan->input_writer[port.global_index];
        if (writer!=TEMPO_ID_ANY && parent->plan->exchange[writer].kind!=kind)
            return tempo__runtime_fail(parent,TEMPO_ERR_UNSUPPORTED,"hybrid composite '%s' input %u: connection kind disagrees with boundary kind",parent->parts[id].ctx.name,map->parent_port);
        if (target->event_child) for (uint32_t j=0;j<target->n_event_inputs;j++)
            if (target->event_inputs[j].parent_port==map->child_port &&
                (target->event_input_kinds?target->event_input_kinds[j]:TEMPO_COMM_EVENT)!=kind)
                return tempo__runtime_fail(parent,TEMPO_ERR_UNSUPPORTED,"hybrid composite '%s' input %u: nested boundary kind mismatch",parent->parts[id].ctx.name,map->parent_port);
        if (kind==TEMPO_COMM_SAMPLED) features|=TEMPO_FEATURE_CONSTANT_INPUT;
    }
    composite *c=calloc(1,sizeof(*c)); if (!c) return TEMPO_ERR_NO_MEMORY;
    c->inputs=calloc(cfg->n_inputs?cfg->n_inputs:1,sizeof(*c->inputs));
    c->outputs=calloc(cfg->n_outputs?cfg->n_outputs:1,sizeof(*c->outputs));
    c->input_kinds=calloc(cfg->n_inputs?cfg->n_inputs:1,sizeof(*c->input_kinds));
    for (uint32_t i=0;c->input_kinds && i<cfg->n_inputs;i++) c->input_kinds[i]=kinds?kinds[i]:TEMPO_COMM_EVENT;
    if (!c->inputs || !c->outputs || !c->input_kinds) { free(c->inputs); free(c->outputs); free(c->input_kinds); free(c); return TEMPO_ERR_NO_MEMORY; }
    if (cfg->n_inputs) memcpy(c->inputs,cfg->inputs,cfg->n_inputs*sizeof(*c->inputs));
    if (cfg->n_outputs) memcpy(c->outputs,cfg->outputs,cfg->n_outputs*sizeof(*c->outputs));
    c->hybrid=hybrid; c->child=child; c->parent=parent; c->n_inputs=cfg->n_inputs; c->n_outputs=cfg->n_outputs; c->budget=cfg->max_progress_calls;
    tempo_adapter_t adapter={TEMPO_V2_INIT(tempo_adapter_t),.name="composite",
        .capabilities={TEMPO_V2_INIT(tempo_capabilities_v2_t),.features=features,.resolution=resolution},
        .initialize=initialize,.advance=advance,.save_state=save,.restore_state=restore,.release_state=release,.reset=reset,.destroy=destroy};
    if (events) {
        if (!hybrid) adapter.advance=NULL;
        else adapter.boundary=boundary;
        adapter.peek_event=peek_event; adapter.progress_event=progress_event;
    }
    if (hybrid) {
        rc=tempo_runtime_delegate_events(child);
        if (rc<0) { free(c->inputs); free(c->outputs); free(c->input_kinds); free(c); return rc; }
    }
    rc=tempo_runtime_bind(parent,id,&adapter,c);
    if (rc<0) { free(c->inputs); free(c->outputs); free(c->input_kinds); free(c); return rc; }
    child->composition_parent=parent;
    if (events) {
        parent->parts[id].event_child=child; parent->parts[id].event_inputs=c->inputs;
        parent->parts[id].n_event_inputs=c->n_inputs;
        parent->parts[id].event_input_kinds=c->input_kinds;
        parent->parts[id].event_outputs=c->outputs; parent->parts[id].n_event_outputs=c->n_outputs;
    }
    uint32_t height=child->composition_height+1;
    for (tempo_runtime_t *p=parent;p;p=p->composition_parent) { if (p->composition_height<height) p->composition_height=height; height++; }
    return TEMPO_OK;
}

int tempo_composite_bind(tempo_runtime_t *parent,uint32_t id,tempo_runtime_t *child,const tempo_composite_config_t *cfg)
{ return bind_profile(parent,id,child,cfg,false,false,NULL); }
int tempo_event_composite_bind(tempo_runtime_t *parent,uint32_t id,tempo_runtime_t *child,const tempo_composite_config_t *cfg)
{ return bind_profile(parent,id,child,cfg,true,false,NULL); }

int tempo_hybrid_composite_bind(tempo_runtime_t *parent,uint32_t id,tempo_runtime_t *child,const tempo_composite_config_t *cfg)
{ return bind_profile(parent,id,child,cfg,true,true,NULL); }

int tempo_hybrid_composite_bind_mixed(tempo_runtime_t *parent,uint32_t id,tempo_runtime_t *child,
    const tempo_composite_config_t *cfg,const tempo_communication_kind_t *kinds)
{
    if (!cfg || (cfg->n_inputs && !kinds)) return TEMPO_ERR_INVALID_ARG;
    return bind_profile(parent,id,child,cfg,true,true,kinds);
}

typedef struct { tempo_runtime_t *runtime; uint32_t id; const char *name; } event_leaf;
static int collect_leaves(tempo_runtime_t *r,event_leaf **leaves,uint32_t *count,uint32_t *capacity)
{
    for (uint32_t i=0;i<r->plan->n_parts;i++) {
        if (r->parts[i].event_child) { int rc=collect_leaves(r->parts[i].event_child,leaves,count,capacity); if (rc<0) return rc; }
        else {
            if (*count==65536) return TEMPO_ERR_OVERFLOW;
            int rc=TEMPO_RESERVE(leaves,capacity,*count+1,event_leaf); if (rc<0) return rc;
            (*leaves)[(*count)++]=(event_leaf){r,i,r->parts[i].ctx.name};
        }
    }
    return TEMPO_OK;
}
static int leaf_order(const void *a,const void *b) { return strcmp(((const event_leaf *)a)->name,((const event_leaf *)b)->name); }
static int rekey(tempo_runtime_t *r)
{
    for (uint32_t i=0;i<r->plan->n_parts;i++) if (r->parts[i].event_child) {
        int rc=rekey(r->parts[i].event_child); if (rc<0) return rc;
    }
    tempo_delivery_queue_t queue=r->queue; tempo__dq_init(&r->queue,NULL);
    for (uint32_t i=0;i<queue.n;i++) {
        tempo_message_t *m=queue.items[i].record;
        if (m->source!=TEMPO_ID_ANY) {
            if (m->flags&TEMPO_MESSAGE_ROUTED) {
                for (uint32_t j=i;j<queue.n;j++) free(queue.items[j].record);
                tempo__dq_free(&queue); return TEMPO_ERR_UNSUPPORTED;
            }
            m->order.source=r->parts[m->source].stable_id;
        }
        m->order.destination=r->parts[m->destination].stable_id;
        int rc=tempo__runtime_enqueue(r,m);
        if (rc<0) {
            for (uint32_t j=i;j<queue.n;j++) free(queue.items[j].record);
            tempo__dq_free(&queue); return rc;
        }
    }
    tempo__dq_free(&queue);
    for (uint32_t i=0;i<r->n_seeds;i++) r->seeds[i]->order.destination=r->parts[r->seeds[i]->destination].stable_id;
    return TEMPO_OK;
}
static int collect_pending(tempo_runtime_t *r,tempo_message_t ***events,uint32_t *count,uint32_t *capacity)
{
    for (uint32_t i=0;i<r->queue.n;i++) {
        if (*count==UINT32_MAX) return TEMPO_ERR_OVERFLOW;
        int rc=TEMPO_RESERVE(events,capacity,*count+1,tempo_message_t *); if (rc<0) return rc;
        (*events)[(*count)++]=r->queue.items[i].record;
    }
    for (uint32_t i=0;i<r->plan->n_parts;i++) if (r->parts[i].event_child) {
        int rc=collect_pending(r->parts[i].event_child,events,count,capacity); if (rc<0) return rc;
    }
    return TEMPO_OK;
}
static int pending_order(const void *a,const void *b)
{ return tempo_semantic_key_compare(&(*(tempo_message_t *const *)a)->order,&(*(tempo_message_t *const *)b)->order); }
/* Compile aliases into per-leaf-output routes. Only a modeled connection adds
 * delay; walking an output or input boundary is transparent routing. */
static int collect_routes(tempo_runtime_t *owner,tempo_runtime_t *at,uint32_t id,uint32_t output)
{
    tempo_port_desc_t port;
    if (tempo_plan_local_port(at->plan,id,TEMPO_PORT_OUTPUT,output,&port)<0) return TEMPO_ERR_CONFIG;
    for (uint32_t k=at->plan->out_route_off[port.global_index];k<at->plan->out_route_off[port.global_index+1];k++) {
        uint32_t index=at->plan->out_route_idx[k]; const tempo_route_t *route=&at->plan->routes[index];
        if (at->plan->exchange[index].kind!=TEMPO_COMM_EVENT) continue;
        tempo_runtime_t *target=at; uint32_t destination=route->dst_participant;
        uint32_t input=at->plan->inputs[route->dst_global].local_index;
        while (target->parts[destination].event_child) {
            tempo_runtime_part_t *p=&target->parts[destination]; bool found=false;
            for (uint32_t j=0;j<p->n_event_inputs;j++) if (p->event_inputs[j].parent_port==input) {
                if (p->event_input_kinds && p->event_input_kinds[j]!=TEMPO_COMM_EVENT)
                    return tempo__runtime_fail(owner,TEMPO_ERR_UNSUPPORTED,"exact route enters sampled composite input '%s'",p->ctx.name);
                destination=p->event_inputs[j].child_participant; input=p->event_inputs[j].child_port;
                target=p->event_child; found=true; break;
            }
            if (!found) return TEMPO_ERR_CONFIG;
        }
        if (owner->n_event_routes==65536) return TEMPO_ERR_OVERFLOW;
        int rc=TEMPO_RESERVE(&owner->event_routes,&owner->cap_event_routes,owner->n_event_routes+1,tempo_event_route_t);
        if (rc<0) return rc;
        owner->event_routes[owner->n_event_routes++]=(tempo_event_route_t){target,at,destination,input,index,route->delay};
    }
    tempo_runtime_t *parent=at->composition_parent;
    if (parent) for (uint32_t i=0;i<parent->plan->n_parts;i++) {
        tempo_runtime_part_t *p=&parent->parts[i]; if (p->event_child!=at) continue;
        for (uint32_t j=0;j<p->n_event_outputs;j++) {
            const tempo_boundary_map_t *map=&p->event_outputs[j];
            if (map->child_participant==id && map->child_port==output) {
                int rc=collect_routes(owner,parent,i,map->parent_port); if (rc<0) return rc;
            }
        }
    }
    return TEMPO_OK;
}
static int compile_routes(tempo_runtime_t *r)
{
    free(r->event_route_offsets); r->event_route_offsets=calloc((size_t)r->plan->n_output_slots+1,sizeof(uint32_t));
    if (!r->event_route_offsets) return TEMPO_ERR_NO_MEMORY;
    r->n_event_routes=0;
    for (uint32_t i=0;i<r->plan->n_output_slots;i++) {
        const tempo_port_desc_t *p=&r->plan->outputs[i]; r->event_route_offsets[i]=r->n_event_routes;
        if (!r->parts[p->participant_id].event_child) {
            int rc=collect_routes(r,r,p->participant_id,p->local_index); if (rc<0) return rc;
        }
    }
    r->event_route_offsets[r->plan->n_output_slots]=r->n_event_routes;
    for (uint32_t i=0;i<r->plan->n_parts;i++) if (r->parts[i].event_child) {
        int rc=compile_routes(r->parts[i].event_child); if (rc<0) return rc;
    }
    return TEMPO_OK;
}
int tempo__event_tree_compile(tempo_runtime_t *r)
{
    if (!r->n_event_directors) return TEMPO_OK;
    event_leaf *leaves=NULL; uint32_t count=0,capacity=0;
    int rc=collect_leaves(r,&leaves,&count,&capacity); if (rc<0) { free(leaves); return rc; }
    qsort(leaves,count,sizeof(*leaves),leaf_order);
    for (uint32_t i=0;i<count;i++) {
        tempo_runtime_part_t *part=&leaves[i].runtime->parts[leaves[i].id];
        uint64_t need=part->adapter.advance ? TEMPO_FEATURE_VARIABLE_STEP|TEMPO_FEATURE_PRE_EVENT|
            TEMPO_FEATURE_BOUNDARY_EVENTS|TEMPO_FEATURE_RESTORE_COMPLETE|TEMPO_FEATURE_STAGED_EFFECTS : TEMPO_FEATURE_EVENT|TEMPO_FEATURE_REGISTERED_WORK;
        if ((part->caps.features&need)!=need) {
            free(leaves); return tempo__runtime_fail(r,TEMPO_ERR_UNSUPPORTED,"event hierarchy requires registered event leaves or complete restorable hybrid boundaries");
        }
        if (i && !strcmp(leaves[i-1].name,leaves[i].name)) {
            free(leaves); return tempo__runtime_fail(r,TEMPO_ERR_CONFIG,"event hierarchy requires globally unique configured leaf names");
        }
        leaves[i].runtime->parts[leaves[i].id].stable_id=i;
    }
    free(leaves); rc=compile_routes(r);
    if (rc==TEMPO_OK) rc=rekey(r);
    tempo_message_t **pending=NULL; uint32_t n_pending=0,pending_capacity=0;
    if (rc==TEMPO_OK) rc=collect_pending(r,&pending,&n_pending,&pending_capacity);
    if (rc==TEMPO_OK && n_pending) {
        qsort(pending,n_pending,sizeof(*pending),pending_order);
        for (uint32_t i=1;i<n_pending;i++) if (!tempo_semantic_key_compare(&pending[i-1]->order,&pending[i]->order)) {
            free(pending); return tempo__runtime_fail(r,TEMPO_ERR_CONFIG,"event hierarchy initial inputs have colliding semantic keys; configure a common ingress identity space");
        }
    }
    free(pending);
    return rc<0?tempo__runtime_fail(r,rc,"cannot compile event hierarchy routing/order"):TEMPO_OK;
}
