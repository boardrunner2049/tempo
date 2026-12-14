#include <tempo/reference.h>
#include <math.h>
#include <stdlib.h>
#include <string.h>

typedef struct { double x, command; tempo_time_t time; } model_state;
struct tempo_reference {
    tempo_reference_config_t config;
    tempo_adapter_t adapter;
    const tempo_adapter_context_t *context;
    model_state state;
};
static int reset(void *opaque)
{
    tempo_reference_t *m = opaque;
    m->state = (model_state){.x = m->config.initial, .time = m->context->start.time};
    m->context->outputs[0].scalar.f64 = m->state.x;
    return TEMPO_OK;
}
static int initialize(void *opaque, const tempo_adapter_context_t *ctx, tempo_capabilities_v2_t *caps)
{
    tempo_reference_t *m = opaque;
    if (ctx->n_inputs != 2 || ctx->n_outputs != 1 ||
        strcmp(ctx->input_desc[0].name,"in") || strcmp(ctx->input_desc[1].name,"command") ||
        strcmp(ctx->output_desc[0].name,"out") ||
        ctx->input_desc[0].type != TEMPO_TYPE_FLOAT64 ||
        ctx->input_desc[1].type != TEMPO_TYPE_FLOAT64 || ctx->output_desc[0].type != TEMPO_TYPE_FLOAT64)
        return TEMPO_ERR_CONFIG;
    m->context = ctx;
    return reset(m);
}
static int advance(void *opaque, const tempo_time_grant_t *grant, tempo_step_result_t *out)
{
    tempo_reference_t *m = opaque;
    if (grant->allowed.time <= m->state.time) return TEMPO_ERR_INVALID_ARG;
    double u = m->context->inputs[0].scalar.f64 + m->state.command;
    double x = m->state.x + (grant->allowed.time - m->state.time)*1e-9*(m->config.gain*u+m->config.bias);
    if (!isfinite(x)) return TEMPO_ERR_PARTICIPANT;
    m->state.x=x; m->state.time=grant->allowed.time;
    m->context->outputs[0].scalar.f64=x;
    *out=(tempo_step_result_t){.request_id=grant->request_id,.reached=grant->allowed,
        .phase=TEMPO_PRE_EVENT,.reason=TEMPO_TARGET_REACHED};
    return TEMPO_OK;
}
static int publish(tempo_reference_t *m, tempo_tag_t tag)
{
    if (!isfinite(m->state.x)) return TEMPO_ERR_PARTICIPANT;
    m->context->outputs[0].scalar.f64=m->state.x;
    if (m->config.emit_events) {
        tempo_payload_t value={.type=TEMPO_TYPE_FLOAT64,.scalar.f64=m->state.x};
        return tempo_emit(m->context,0,tag,&value);
    }
    return TEMPO_OK;
}
static int event(void *opaque,const tempo_message_t *message)
{
    tempo_reference_t *m=opaque;
    if (message->destination_port!=1) return TEMPO_ERR_CONFIG;
    if (!isfinite(message->value.scalar.f64)) return TEMPO_ERR_PARTICIPANT;
    if (m->config.kind==TEMPO_REFERENCE_INTEGRATOR) {
        if (m->state.time!=message->receive.time) return TEMPO_ERR_TIME_REGRESSION;
        m->state.command=message->value.scalar.f64;
        return TEMPO_OK;
    }
    m->state.x+=m->config.gain*message->value.scalar.f64+m->config.bias;
    m->state.time=message->receive.time;
    return publish(m,message->receive);
}
static int activate(void *opaque,tempo_tag_t tag)
{
    tempo_reference_t *m=opaque;
    m->state.x+=m->config.gain*(1+m->context->inputs[0].scalar.f64)+m->config.bias;
    m->state.time=tag.time;
    return publish(m,tag);
}
static int evaluate(void *opaque)
{
    tempo_reference_t *m=opaque;
    double y=m->config.bias+m->config.gain*m->context->inputs[0].scalar.f64;
    if (!isfinite(y)) return TEMPO_ERR_PARTICIPANT;
    m->context->outputs[0].scalar.f64=y;
    return TEMPO_OK;
}
static int boundary(void *opaque,tempo_tag_t tag) { return TEMPO_OK; }
static int output_bound(void *opaque,tempo_bound_t *bound)
{
    /* This integrator never emits exact events, autonomously or in response to
     * input. Its sampled candidate outputs are handled by numerical exchange. */
    *bound=(tempo_bound_t){.tag={TEMPO_TIME_NEVER,0},.known=1,.phase=TEMPO_CLOSED_BOUNDARY};
    return TEMPO_OK;
}
static int save(void *opaque,void **token,size_t *bytes)
{
    *token=malloc(sizeof(model_state)); if (!*token) return TEMPO_ERR_NO_MEMORY;
    *(model_state *)*token=((tempo_reference_t *)opaque)->state;
    *bytes=sizeof(model_state); return TEMPO_OK;
}
static int restore(void *opaque,const void *token)
{
    ((tempo_reference_t *)opaque)->state=*(const model_state *)token; return TEMPO_OK;
}
static void release(void *opaque,void *token) { free(token); }
static void destroy(void *opaque) { tempo_reference_free(opaque); }
int tempo_reference_new(const tempo_reference_config_t *config,tempo_reference_t **out)
{
    if (!out) return TEMPO_ERR_INVALID_ARG;
    *out=NULL;
    if (!config || config->abi_version!=TEMPO_ABI_V2 || config->struct_size!=sizeof(*config) ||
        config->kind<TEMPO_REFERENCE_INTEGRATOR || config->kind>TEMPO_REFERENCE_COUNTER ||
        config->emit_events>1 || (config->emit_events && config->kind!=TEMPO_REFERENCE_COUNTER) ||
        !isfinite(config->initial) || !isfinite(config->gain) || !isfinite(config->bias)) return TEMPO_ERR_CONFIG;
    tempo_reference_t *m=calloc(1,sizeof(*m)); if (!m) return TEMPO_ERR_NO_MEMORY;
    m->config=*config;
    uint64_t features=TEMPO_FEATURE_RESTORE_COMPLETE|TEMPO_FEATURE_REPLAYABLE|
        TEMPO_FEATURE_STAGED_EFFECTS|TEMPO_FEATURE_RESET|TEMPO_FEATURE_CONSTANT_INPUT;
    if (config->kind==TEMPO_REFERENCE_INTEGRATOR)
        features|=TEMPO_FEATURE_VARIABLE_STEP|TEMPO_FEATURE_PRE_EVENT|TEMPO_FEATURE_EVENT|TEMPO_FEATURE_BOUNDARY_EVENTS|TEMPO_FEATURE_OUTPUT_BOUND;
    else if (config->kind==TEMPO_REFERENCE_ALGEBRAIC) features|=TEMPO_FEATURE_EVALUATE;
    else features|=TEMPO_FEATURE_EVENT|TEMPO_FEATURE_REGISTERED_WORK|TEMPO_FEATURE_PERIODIC;
    m->adapter=(tempo_adapter_t){TEMPO_V2_INIT(tempo_adapter_t),.name="reference",
        .capabilities={TEMPO_V2_INIT(tempo_capabilities_v2_t),.features=features,.resolution=1},
        .initialize=initialize,.save_state=save,.restore_state=restore,.release_state=release,.reset=reset,.destroy=destroy};
    if (config->kind==TEMPO_REFERENCE_INTEGRATOR) {m->adapter.advance=advance;m->adapter.event=event;m->adapter.boundary=boundary;m->adapter.output_bound=output_bound;}
    else if (config->kind==TEMPO_REFERENCE_ALGEBRAIC) m->adapter.evaluate=evaluate;
    else {m->adapter.event=event;m->adapter.activate=activate;}
    *out=m; return TEMPO_OK;
}
const tempo_adapter_t *tempo_reference_adapter(const tempo_reference_t *m) {return m?&m->adapter:NULL;}
void tempo_reference_free(tempo_reference_t *m) {free(m);}
