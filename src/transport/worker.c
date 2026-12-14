#include "tempo/worker.h"
#include "../runtime/adapter_host.h"
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
struct tempo_worker {
    tempo_adapter_host_t host;
    const tempo_plan_t *plan;
    tempo_worker_config_t cfg;
    tempo_adapter_t adapter;
    tempo_capabilities_v2_t caps;
    tempo_adapter_context_t ctx;
    void *self;
    tempo_port_desc_t *in_desc,*out_desc;
    tempo_slot_t *inputs,*outputs;
    uint8_t *input_bytes,*output_bytes;
    tempo_sample_provenance_t *provenance;
    tempo_worker_effect_t **effects;
    uint32_t count;
    uint64_t bytes,last_request;
    tempo_tag_t reached,callback_tag;
    tempo_time_grant_t grant;
    tempo_semantic_key_t last_event;
    bool started,active,initializing,advancing,awaiting,finished,has_event,owns_self;
    int failure;
    char error[384];
};
#define PROFILE (TEMPO_FEATURE_EVENT|TEMPO_FEATURE_REGISTERED_WORK|TEMPO_FEATURE_PRE_EVENT|TEMPO_FEATURE_VARIABLE_STEP|TEMPO_FEATURE_EARLY_RETURN|TEMPO_FEATURE_REPLAYABLE|TEMPO_FEATURE_STAGED_EFFECTS|TEMPO_FEATURE_OUTPUT_BOUND|TEMPO_FEATURE_KNOWN_ACTIVITY)
static int fail(tempo_worker_t *w,int code,const char *message)
{
    if (!w->failure) {
        w->failure=code<0?code:TEMPO_ERR_PARTICIPANT;
        snprintf(w->error,sizeof(w->error),"worker participant '%s' request %llu at %llu:%u: %s",w->ctx.name,
            (unsigned long long)w->last_request,(unsigned long long)w->reached.time,w->reached.microstep,message);
    }
    return w->failure;
}
static int unsupported_result(const tempo_adapter_context_t *ctx,tempo_model_result_kind_t kind,int32_t code,const char *message,uint32_t size)
{ return fail(ctx->host,TEMPO_ERR_UNSUPPORTED,"worker profile does not support MODEL_RESULTS"); }

static int payload(tempo_worker_t *w,const tempo_port_desc_t *d,const tempo_payload_t *v)
{
    if (!v || v->type!=d->type) return fail(w,TEMPO_ERR_TYPE_MISMATCH,"port payload type mismatch");
    if (v->type==TEMPO_TYPE_BYTES) {
        if (v->size>d->max_bytes || v->size>w->cfg.max_payload || (v->size && !v->bytes))
            return fail(w,TEMPO_ERR_OVERFLOW,"payload exceeds configured port/worker limit or has missing bytes");
    } else if (v->size || v->bytes || (v->type==TEMPO_TYPE_FLOAT64 && !isfinite(v->scalar.f64)) ||
               (v->type==TEMPO_TYPE_FLOAT32 && !isfinite(v->scalar.f32)))
        return fail(w,TEMPO_ERR_PARTICIPANT,"malformed/nonfinite scalar payload");
    return TEMPO_OK;
}
static int capture(const tempo_adapter_context_t *ctx,tempo_worker_effect_kind_t kind,uint32_t port,
                   tempo_tag_t production,tempo_tag_t receive,const tempo_payload_t *v)
{
    tempo_worker_t *w=ctx->host;
    if (!w || ctx!=&w->ctx) return TEMPO_ERR_STATE;
    if (w->failure) return w->failure;
    if (!w->active) return fail(w,TEMPO_ERR_STATE,"emission outside an authorized callback");
    bool timer=kind==TEMPO_WORKER_TIMER;
    if (port>=(timer?ctx->n_inputs:ctx->n_outputs)) return fail(w,TEMPO_ERR_INVALID_ARG,"invalid effect port");
    if ((!w->advancing && tempo_tag_cmp(production,w->callback_tag)) ||
        (w->advancing && (tempo_tag_cmp(production,w->callback_tag)<0 || tempo_tag_cmp(production,w->grant.allowed)>0)))
        return fail(w,TEMPO_ERR_PARTICIPANT,"effect production outside callback grant");
    if (timer && (receive.time==TEMPO_TIME_NEVER || tempo_tag_cmp(receive,production)<(w->initializing?0:1)))
        return fail(w,TEMPO_ERR_TIME_REGRESSION,"timer must follow its production tag");
    int rc=payload(w,timer?&w->in_desc[port]:&w->out_desc[port],v); if (rc<0) return rc;
    size_t bytes=sizeof(tempo_worker_effect_t)+v->size;
    if (w->count==w->cfg.max_effects || bytes>w->cfg.max_effect_bytes-w->bytes)
        return fail(w,TEMPO_ERR_OVERFLOW,"operation effect budget exhausted");
    tempo_worker_effect_t *e=malloc(bytes); if (!e) return fail(w,TEMPO_ERR_NO_MEMORY,"cannot retain effect");
    *e=(tempo_worker_effect_t){.kind=kind,.port=port,.production=production,.receive=receive,.value=*v};
    e->value.bytes=NULL;
    if (v->size) { e->value.bytes=(const uint8_t *)(e+1); memcpy((void *)e->value.bytes,v->bytes,v->size); }
    w->effects[w->count++]=e; w->bytes+=bytes; return TEMPO_OK;
}
static int emit(const tempo_adapter_context_t *ctx,uint32_t port,tempo_tag_t production,const tempo_payload_t *v)
{ return capture(ctx,TEMPO_WORKER_EMIT,port,production,production,v); }
static int schedule(const tempo_adapter_context_t *ctx,uint32_t port,const tempo_tag_t *production,tempo_tag_t receive,const tempo_payload_t *v)
{
    tempo_worker_t *w=ctx->host;
    return capture(ctx,TEMPO_WORKER_TIMER,port,production?*production:w->callback_tag,receive,v);
}
static int caps_valid(tempo_worker_t *w,const tempo_capabilities_v2_t *c)
{
    uint64_t f=c->features;
    if(f&TEMPO_FEATURE_MODEL_RESULTS) return fail(w,TEMPO_ERR_UNSUPPORTED,"worker profile does not implement MODEL_RESULTS transport");
    if (c->abi_version!=TEMPO_ABI_V2 || c->struct_size!=sizeof(*c) ||
        f&~((UINT64_C(1)<<17)-1) || (f&TEMPO_FEATURE_EVENT_DIRECTOR))
        return fail(w,TEMPO_ERR_UNSUPPORTED,"worker supports leaf adapters with known capability ABI only");
    if (!c->resolution || c->period==TEMPO_TIME_NEVER || c->phase==TEMPO_TIME_NEVER ||
        (c->period && c->phase>=c->period) || (f&TEMPO_FEATURE_VARIABLE_STEP && c->fixed_step) ||
        (w->adapter.advance && !(f&TEMPO_FEATURE_VARIABLE_STEP) && !c->fixed_step))
        return fail(w,TEMPO_ERR_CONFIG,"invalid worker step/resolution contract");
    if ((f&TEMPO_FEATURE_EVENT && !w->adapter.event) || (f&TEMPO_FEATURE_VARIABLE_STEP && !w->adapter.advance) ||
        (f&TEMPO_FEATURE_OUTPUT_BOUND && !w->adapter.output_bound) || (f&TEMPO_FEATURE_KNOWN_ACTIVITY && !w->adapter.next_activity) ||
        (f&TEMPO_FEATURE_REGISTERED_WORK && !(f&TEMPO_FEATURE_EVENT)))
        return fail(w,TEMPO_ERR_UNSUPPORTED,"worker capability lacks its native callback");
    /* PERIODIC is an optional operation, not a request to activate it. This
     * profile projects it away; only a required period/phase prevents event-only
     * reuse of the same adapter. No remote activation is silently performed. */
    if (c->period || c->phase) return fail(w,TEMPO_ERR_UNSUPPORTED,"required periodic worker activation profile unavailable");
    return TEMPO_OK;
}
tempo_worker_t *tempo_worker_new(const tempo_plan_t *plan,const tempo_worker_config_t *cfg,const tempo_adapter_t *a,void *self)
{
    if (!plan || !cfg || !a || cfg->abi_version!=TEMPO_ABI_V2 || cfg->struct_size!=sizeof(*cfg) ||
        a->abi_version!=TEMPO_ABI_V2 || a->struct_size!=sizeof(*a) || !a->initialize ||
        cfg->participant>=tempo_plan_n_participants(plan) || cfg->start>=tempo_plan_end_time(plan) ||
        !cfg->max_effects || cfg->max_effects>1048576 || !cfg->max_payload || !cfg->max_effect_bytes || cfg->_reserved) return NULL;
    tempo_worker_t *w=calloc(1,sizeof(*w)); if (!w) return NULL;
    w->host=(tempo_adapter_host_t){.emit=emit,.schedule=schedule,.result=unsupported_result}; w->plan=plan; w->cfg=*cfg; w->adapter=*a; w->self=self;
    w->ctx=(tempo_adapter_context_t){TEMPO_V2_INIT(tempo_adapter_context_t),.participant_id=cfg->participant,
        .name=tempo_plan_participant_name(plan,cfg->participant),.n_inputs=tempo_plan_n_inputs(plan,cfg->participant),
        .n_outputs=tempo_plan_n_outputs(plan,cfg->participant),.host=w,.start={cfg->start,0}};
    w->reached=w->ctx.start;
    w->in_desc=calloc(w->ctx.n_inputs,sizeof(*w->in_desc)); w->out_desc=calloc(w->ctx.n_outputs,sizeof(*w->out_desc));
    w->provenance=calloc(w->ctx.n_inputs,sizeof(*w->provenance)); w->effects=calloc(cfg->max_effects,sizeof(*w->effects));
    if ((w->ctx.n_inputs && (!w->in_desc || !w->provenance)) || (w->ctx.n_outputs && !w->out_desc) || !w->effects) goto error;
    for (uint32_t i=0;i<w->ctx.n_inputs;i++) if (tempo_plan_local_port(plan,cfg->participant,TEMPO_PORT_INPUT,i,&w->in_desc[i])<0) goto error;
    for (uint32_t i=0;i<w->ctx.n_outputs;i++) if (tempo_plan_local_port(plan,cfg->participant,TEMPO_PORT_OUTPUT,i,&w->out_desc[i])<0) goto error;
    if (tempo__slots_new(w->in_desc,w->ctx.n_inputs,&w->inputs,&w->input_bytes)<0 ||
        tempo__slots_new(w->out_desc,w->ctx.n_outputs,&w->outputs,&w->output_bytes)<0) goto error;
    w->ctx.inputs=w->inputs; w->ctx.outputs=w->outputs; w->ctx.input_desc=w->in_desc; w->ctx.output_desc=w->out_desc; w->ctx.input_provenance=w->provenance;
    w->caps=a->capabilities; w->owns_self=true; return w;
error:
    tempo_worker_free(w); return NULL;
}
void tempo_worker_free(tempo_worker_t *w)
{
    if (!w) return;
    if (w->owns_self && w->adapter.destroy) w->adapter.destroy(w->self);
    for (uint32_t i=0;i<w->count;i++) free(w->effects[i]);
    free(w->effects); free(w->inputs); free(w->outputs); free(w->input_bytes); free(w->output_bytes);
    free(w->in_desc); free(w->out_desc); free(w->provenance); free(w);
}
static int outputs_valid(tempo_worker_t *w)
{
    for (uint32_t i=0;i<w->ctx.n_outputs;i++) {
        const tempo_slot_t *s=&w->outputs[i]; const tempo_port_desc_t *d=&w->out_desc[i];
        tempo_payload_t v={.type=d->type}; memcpy(&v.scalar,&s->scalar,sizeof(v.scalar));
        if (d->type==TEMPO_TYPE_BYTES) { v.bytes=s->bytes; v.size=s->len; }
        if (payload(w,d,&v)<0) return w->failure;
    }
    return TEMPO_OK;
}
static int complete(tempo_worker_t *w,int rc)
{
    w->active=w->initializing=w->advancing=false;
    if (rc!=TEMPO_OK || w->failure) return fail(w,rc,"native callback failed");
    if (outputs_valid(w)<0) return w->failure;
    w->awaiting=true; return TEMPO_OK;
}
int tempo_worker_start(tempo_worker_t *w)
{
    if (!w) return TEMPO_ERR_INVALID_ARG;
    if (w->failure) return w->failure;
    if (w->started) return TEMPO_ERR_STATE;
    w->started=true;
    if (caps_valid(w,&w->caps)<0) return w->failure;
    for (uint32_t i=0;i<tempo_plan_n_routes(w->plan);i++) {
        tempo_route_t route; tempo_connection_config_t exchange;
        tempo_plan_route(w->plan,i,&route); tempo_plan_connection_config(w->plan,i,&exchange);
        if ((route.src_participant==w->cfg.participant || route.dst_participant==w->cfg.participant) && exchange.kind!=TEMPO_COMM_EVENT)
            return fail(w,TEMPO_ERR_UNSUPPORTED,"worker exact-event profile rejects sampled/legacy connection");
    }
    w->active=w->initializing=true; w->callback_tag=w->reached;
    tempo_capabilities_v2_t actual=w->caps;
    int rc=w->adapter.initialize(w->self,&w->ctx,&actual);
    w->active=w->initializing=false;
    if (rc!=TEMPO_OK || w->failure) return fail(w,rc,"native initialization failed");
    if (caps_valid(w,&actual)<0) return w->failure;
    if (actual.features&~w->caps.features) return fail(w,TEMPO_ERR_PARTICIPANT,"initialization expanded capabilities");
    w->caps=actual; return complete(w,TEMPO_OK);
}
int tempo_worker_capabilities(const tempo_worker_t *w,tempo_capabilities_v2_t *out)
{
    if (!w || !out) return TEMPO_ERR_INVALID_ARG;
    memset(out,0,sizeof(*out)); if (w->failure) return w->failure;
    *out=w->caps; out->features&=PROFILE; out->period=out->phase=0; return TEMPO_OK;
}
static int ready(tempo_worker_t *w)
{
    if (!w) return TEMPO_ERR_INVALID_ARG;
    if (w->failure) return w->failure;
    if (!w->started || w->active || w->finished) return TEMPO_ERR_STATE;
    return w->awaiting?TEMPO_WAITING:TEMPO_OK;
}
int tempo_worker_advance(tempo_worker_t *w,const tempo_time_grant_t *g,tempo_step_result_t *out)
{
    if (!g || !out) return TEMPO_ERR_INVALID_ARG;
    memset(out,0,sizeof(*out)); int rc=ready(w); if (rc!=TEMPO_OK) return rc;
    if (!w->adapter.advance) return fail(w,TEMPO_ERR_UNSUPPORTED,"advance callback unavailable");
    if (g->provisional) return fail(w,TEMPO_ERR_UNSUPPORTED,"distributed optimistic grant unavailable");
    if (!g->request_id || g->request_id<=w->last_request || g->allowed.time<=w->reached.time ||
        tempo_tag_cmp(g->allowed,tempo_tag(tempo_plan_end_time(w->plan),0))>0 ||
        (g->phase!=TEMPO_PRE_EVENT && g->phase!=TEMPO_CLOSED_BOUNDARY) ||
        (g->phase==TEMPO_PRE_EVENT && !(w->caps.features&TEMPO_FEATURE_PRE_EVENT)) ||
        g->allowed.time%w->caps.resolution ||
        (w->caps.fixed_step && (g->allowed.time-w->reached.time)%w->caps.fixed_step))
        return fail(w,TEMPO_ERR_STATE,"invalid, stale or incompatible grant");
    w->last_request=g->request_id; w->grant=*g; w->callback_tag=w->reached; w->active=w->advancing=true;
    *out=(tempo_step_result_t){.request_id=g->request_id,.reached=w->reached,.phase=TEMPO_PRE_EVENT,.reason=TEMPO_ERROR};
    rc=w->adapter.advance(w->self,g,out);
    if (complete(w,rc)<0) return w->failure;
    if (out->request_id!=g->request_id || out->reason<TEMPO_TARGET_REACHED || out->reason>TEMPO_FINISHED ||
        (out->phase!=TEMPO_PRE_EVENT && out->phase!=TEMPO_CLOSED_BOUNDARY) || tempo_tag_cmp(out->reached,w->reached)<0 ||
        tempo_tag_cmp(out->reached,g->allowed)>0 || (!tempo_tag_cmp(out->reached,g->allowed) && out->phase>g->phase) ||
        out->reached.time%w->caps.resolution || (out->reason==TEMPO_TARGET_REACHED && tempo_tag_cmp(out->reached,g->allowed)) ||
        (out->reason==TEMPO_EVENT && tempo_tag_cmp(out->reached,g->allowed)<0 && !(w->caps.features&TEMPO_FEATURE_EARLY_RETURN)))
        return fail(w,TEMPO_ERR_PARTICIPANT,"native reached result violates grant");
    for (uint32_t i=0;i<w->count;i++) if (tempo_tag_cmp(w->effects[i]->production,out->reached)>0 ||
        (w->effects[i]->kind==TEMPO_WORKER_TIMER && tempo_tag_cmp(w->effects[i]->receive,out->reached)<0))
        return fail(w,TEMPO_ERR_PARTICIPANT,"effect lies after reached time or timer was overrun");
    w->reached=out->reached; w->finished=out->reason==TEMPO_FINISHED; return TEMPO_OK;
}
int tempo_worker_event(tempo_worker_t *w,const tempo_message_t *m)
{
    if (!m) return TEMPO_ERR_INVALID_ARG;
    int rc=ready(w); if (rc!=TEMPO_OK) return rc;
    if (!(w->caps.features&TEMPO_FEATURE_EVENT) || !w->adapter.event) return fail(w,TEMPO_ERR_UNSUPPORTED,"event reaction unavailable");
    if (m->destination!=w->cfg.participant || m->destination_port>=w->ctx.n_inputs || !m->instance ||
        tempo_tag_cmp(m->receive,m->production)<0 || tempo_tag_cmp(m->receive,m->order.tag) ||
        m->receive.time>=tempo_plan_end_time(w->plan) || tempo_tag_cmp(m->receive,w->reached)<0 ||
        (w->adapter.advance && m->receive.time!=w->reached.time) ||
        (w->has_event && tempo_semantic_key_compare(&m->order,&w->last_event)<=0) ||
        (m->flags&TEMPO_MESSAGE_PROVISIONAL) || m->trial)
        return fail(w,TEMPO_ERR_PARTICIPANT,"event is late, unordered, provisional or outside the authorized boundary");
    if (payload(w,&w->in_desc[m->destination_port],&m->value)<0) return w->failure;
    tempo_slot_t *slot=&w->inputs[m->destination_port];
    if (slot->generation==UINT64_MAX) return fail(w,TEMPO_ERR_OVERFLOW,"input generation exhausted");
    slot->generation++; memcpy(&slot->scalar,&m->value.scalar,sizeof(slot->scalar));
    slot->len=m->value.size; if (slot->len) memcpy(slot->bytes,m->value.bytes,slot->len);
    w->active=true; w->callback_tag=m->receive;
    rc=w->adapter.event(w->self,m); if (complete(w,rc)<0) return w->failure;
    w->reached=m->receive; w->last_event=m->order; w->has_event=true; return TEMPO_OK;
}
int tempo_worker_output_bound(tempo_worker_t *w,tempo_bound_t *out)
{
    if (!out) return TEMPO_ERR_INVALID_ARG;
    memset(out,0,sizeof(*out)); int rc=ready(w); if (rc!=TEMPO_OK) return rc;
    if (!(w->caps.features&TEMPO_FEATURE_OUTPUT_BOUND)) return TEMPO_OK;
    rc=w->adapter.output_bound(w->self,out);
    if (rc!=TEMPO_OK || w->failure) return fail(w,rc,"output bound callback failed");
    if (out->known>1 || (out->phase!=TEMPO_PRE_EVENT && out->phase!=TEMPO_CLOSED_BOUNDARY)) return fail(w,TEMPO_ERR_PARTICIPANT,"malformed output bound");
    return TEMPO_OK;
}
int tempo_worker_next_activity(tempo_worker_t *w,tempo_tag_t *out)
{
    if (!out) return TEMPO_ERR_INVALID_ARG;
    *out=tempo_tag(TEMPO_TIME_NEVER,0); int rc=ready(w); if (rc!=TEMPO_OK) return rc;
    if (!(w->caps.features&TEMPO_FEATURE_KNOWN_ACTIVITY)) return TEMPO_OK;
    rc=w->adapter.next_activity(w->self,out);
    if (rc!=TEMPO_OK || w->failure) return fail(w,rc,"next activity callback failed");
    if (tempo_tag_cmp(*out,w->reached)<0) return fail(w,TEMPO_ERR_PARTICIPANT,"known activity precedes reached tag");
    return TEMPO_OK;
}
tempo_tag_t tempo_worker_reached(const tempo_worker_t *w) { return w?w->reached:tempo_tag(TEMPO_TIME_NEVER,0); }
size_t tempo_worker_effect_count(const tempo_worker_t *w) { return w && !w->failure && w->awaiting?w->count:0; }
const tempo_worker_effect_t *tempo_worker_effect(const tempo_worker_t *w,size_t i)
{ return i<tempo_worker_effect_count(w)?w->effects[i]:NULL; }
int tempo_worker_acknowledge(tempo_worker_t *w)
{
    if (!w) return TEMPO_ERR_INVALID_ARG;
    if (w->failure) return w->failure;
    if (!w->awaiting || w->active) return TEMPO_ERR_STATE;
    for (uint32_t i=0;i<w->count;i++) free(w->effects[i]);
    w->count=0; w->bytes=0; w->awaiting=false; return TEMPO_OK;
}
const char *tempo_worker_error(const tempo_worker_t *w) { return w?w->error:"invalid worker"; }

const tempo_plan_t *tempo_worker_plan(const tempo_worker_t *w) { return w?w->plan:NULL; }
tempo_worker_config_t tempo_worker_configuration(const tempo_worker_t *w)
{ return w?w->cfg:(tempo_worker_config_t){0}; }

int tempo_worker_value(const tempo_worker_t *w,uint32_t output,tempo_payload_t *out)
{
    if (!w || !out || output>=w->ctx.n_outputs) return TEMPO_ERR_INVALID_ARG;
    memset(out,0,sizeof(*out)); if (w->failure) return w->failure;
    if (!w->started || w->active) return TEMPO_ERR_STATE;
    const tempo_slot_t *s=&w->outputs[output]; out->type=w->out_desc[output].type;
    memcpy(&out->scalar,&s->scalar,sizeof(out->scalar));
    if (out->type==TEMPO_TYPE_BYTES) { out->size=s->len; out->bytes=s->len?s->bytes:NULL; }
    return TEMPO_OK;
}
