#ifndef TEMPO_TEST_TIMING_FIXTURE_H
#define TEMPO_TEST_TIMING_FIXTURE_H
typedef struct model {
    const tempo_adapter_context_t *ctx;
    tempo_time_t time,delivered;
    double integral;
    unsigned source,emitted,reactions,destroyed,overshoot,ignore_failure;
} model;
static int initialize(void *self,const tempo_adapter_context_t *ctx,tempo_capabilities_v2_t *actual)
{ model *m=self; m->ctx=ctx; m->time=ctx->start.time; return TEMPO_OK; }
static int advance(void *self,const tempo_time_grant_t *g,tempo_step_result_t *out)
{
    model *m=self;
    *out=(tempo_step_result_t){.request_id=g->request_id,.reached=g->allowed,.phase=g->phase,.reason=TEMPO_TARGET_REACHED};
    if (m->overshoot) { out->reached.time++; return TEMPO_OK; }
    if (m->ignore_failure) { tempo_payload_t bad={.type=TEMPO_TYPE_FLOAT64,.scalar.f64=1}; tempo_emit(m->ctx,99,g->allowed,&bad); return TEMPO_OK; }
    if (m->source && !m->emitted && g->allowed.time>=300000) {
        m->time=300000; m->emitted++;
        out->reached=tempo_tag(m->time,0); out->phase=TEMPO_CLOSED_BOUNDARY; out->reason=TEMPO_EVENT;
        tempo_payload_t one={.type=TEMPO_TYPE_FLOAT64,.scalar.f64=1};
        return tempo_emit(m->ctx,0,out->reached,&one);
    }
    if (!m->source) m->integral+=(g->allowed.time-m->time)*m->ctx->inputs[0].scalar.f64;
    m->time=g->allowed.time; if (!m->source && m->ctx->n_outputs) m->ctx->outputs[0].scalar.f64=m->integral; return TEMPO_OK;
}
static int event(void *self,const tempo_message_t *e)
{ model *m=self; if (m->time!=e->receive.time) return TEMPO_ERR_PARTICIPANT; m->reactions++; m->delivered=e->receive.time; return TEMPO_OK; }
static int bound(void *self,tempo_bound_t *b)
{ model *m=self; *b=(tempo_bound_t){.known=1,.tag={m->source&&!m->emitted?300000:TEMPO_TIME_NEVER,0},.phase=TEMPO_PRE_EVENT}; return TEMPO_OK; }
static void destroy(void *self) { ((model *)self)->destroyed++; }
static const tempo_adapter_t adapter={TEMPO_V2_INIT(tempo_adapter_t),.name="worker-fixture",
    .capabilities={TEMPO_V2_INIT(tempo_capabilities_v2_t),.resolution=1,
        .features=TEMPO_FEATURE_EVENT|TEMPO_FEATURE_VARIABLE_STEP|TEMPO_FEATURE_PRE_EVENT|TEMPO_FEATURE_EARLY_RETURN|TEMPO_FEATURE_OUTPUT_BOUND},
    .initialize=initialize,.advance=advance,.event=event,.output_bound=bound,.destroy=destroy};
static tempo_plan_t *plan(tempo_time_t delay,bool reverse,uint32_t *src,uint32_t *dst)
{
    tempo_federation_spec_t *s=tempo_spec_new(); OK(tempo_spec_set_end_time(s,2000000));
    if (reverse) { OK(tempo_spec_add_participant(s,"destination","fixture",dst)); OK(tempo_spec_add_participant(s,"source","fixture",src)); }
    else { OK(tempo_spec_add_participant(s,"source","fixture",src)); OK(tempo_spec_add_participant(s,"destination","fixture",dst)); }
    OK(tempo_spec_add_port(s,*src,"out",TEMPO_PORT_OUTPUT,TEMPO_TYPE_FLOAT64,0,NULL));
    OK(tempo_spec_add_port(s,*dst,"in",TEMPO_PORT_INPUT,TEMPO_TYPE_FLOAT64,0,NULL));
    OK(tempo_spec_add_port(s,*dst,"state",TEMPO_PORT_OUTPUT,TEMPO_TYPE_FLOAT64,0,NULL));
    tempo_connection_config_t c={TEMPO_V2_INIT(tempo_connection_config_t),.kind=TEMPO_COMM_EVENT,.delay=delay};
    OK(tempo_spec_connect(s,"source.out","destination.in",&c,NULL));
    tempo_plan_t *p=tempo_compile(s,NULL); CHECK(p); tempo_spec_free(s); return p;
}
#endif
