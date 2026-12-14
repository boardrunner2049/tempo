#include "tempo/tempo.h"
#include "tempo_test.h"
#define CHECK_OK(call) CHECK_I((call),TEMPO_OK)

typedef struct { tempo_time_t time; double x,u; unsigned events,ticks; } state;
typedef struct { const tempo_adapter_context_t *ctx; state s; bool continuous; unsigned saves,releases; } model;
static int initialize(void *self,const tempo_adapter_context_t *ctx,tempo_capabilities_v2_t *actual)
{
    model *m=self; m->ctx=ctx; m->s=(state){.time=ctx->start.time,.u=1};
    ctx->outputs[0].scalar.f64=0; return TEMPO_OK;
}
static int advance(void *self,const tempo_time_grant_t *g,tempo_step_result_t *out)
{
    model *m=self; CHECK(g->allowed.time>m->s.time);
    m->s.x+=(double)(g->allowed.time-m->s.time)*m->s.u; m->s.time=g->allowed.time;
    m->ctx->outputs[0].scalar.f64=m->s.x;
    *out=(tempo_step_result_t){.request_id=g->request_id,.reached=g->allowed,
        .phase=TEMPO_PRE_EVENT,.reason=TEMPO_TARGET_REACHED}; return TEMPO_OK;
}
static int event(void *self,const tempo_message_t *message)
{
    model *m=self;
    if (m->continuous) CHECK_U64(m->s.time,message->receive.time);
    m->s.time=message->receive.time; m->s.u=message->value.scalar.f64; m->s.events++;
    return TEMPO_OK;
}
static int activate(void *self,tempo_tag_t tag)
{
    model *m=self; m->s.time=tag.time; m->s.ticks++; return TEMPO_OK;
}
static int boundary(void *self,tempo_tag_t tag) { return TEMPO_OK; }
static int save(void *self,void **token,size_t *bytes)
{
    model *m=self; state *s=malloc(sizeof(*s)); if (!s) return TEMPO_ERR_NO_MEMORY;
    *s=m->s; *token=s; *bytes=sizeof(*s); m->saves++; return TEMPO_OK;
}
static int restore(void *self,const void *token) { ((model *)self)->s=*(const state *)token; return TEMPO_OK; }
static void release(void *self,void *token) { ((model *)self)->releases++; free(token); }
static int reset(void *self)
{
    model *m=self; m->s=(state){.time=m->ctx->start.time,.u=1}; m->ctx->outputs[0].scalar.f64=0;
    return TEMPO_OK;
}
static tempo_adapter_t adapter(bool continuous,bool periodic)
{
    tempo_adapter_t a={TEMPO_V2_INIT(tempo_adapter_t),.name="limit-model",
        .capabilities={TEMPO_V2_INIT(tempo_capabilities_v2_t),.resolution=1,
            .features=TEMPO_FEATURE_EVENT|TEMPO_FEATURE_REGISTERED_WORK|TEMPO_FEATURE_RESET|
                TEMPO_FEATURE_RESTORE_COMPLETE|TEMPO_FEATURE_STAGED_EFFECTS|TEMPO_FEATURE_CONSTANT_INPUT},
        .initialize=initialize,.event=event,.save_state=save,.restore_state=restore,.release_state=release,.reset=reset};
    if (continuous) { a.advance=advance; a.boundary=boundary;
        a.capabilities.features|=TEMPO_FEATURE_VARIABLE_STEP|TEMPO_FEATURE_PRE_EVENT|TEMPO_FEATURE_BOUNDARY_EVENTS; }
    if (periodic) { a.activate=activate; a.capabilities.features|=TEMPO_FEATURE_PERIODIC; }
    return a;
}
static void run_profile(const char *name,bool adaptive)
{
    bool numerical=!strcmp(name,"numerical"),hybrid=!strcmp(name,"hybrid"),
        conservative=!strcmp(name,"conservative"),periodic=!strcmp(name,"periodic");
    model m={.continuous=numerical||hybrid||conservative};
    tempo_federation_spec_t *spec=tempo_spec_new(); CHECK(spec);
    CHECK_OK(tempo_spec_set_policy(spec,name)); CHECK_OK(tempo_spec_set_end_time(spec,20));
    uint32_t id; CHECK_OK(tempo_spec_add_participant(spec,"model","limit-model",&id));
    CHECK_OK(tempo_spec_add_port(spec,id,"in",TEMPO_PORT_INPUT,TEMPO_TYPE_FLOAT64,0,NULL));
    CHECK_OK(tempo_spec_add_port(spec,id,"out",TEMPO_PORT_OUTPUT,TEMPO_TYPE_FLOAT64,0,NULL));
    tempo_diagnostics_t diagnostic; tempo_plan_t *plan=tempo_compile(spec,&diagnostic); CHECK(plan);
    tempo_runtime_config_t config={TEMPO_V2_INIT(tempo_runtime_config_t),.end=20,.work_budget=1,
        .max_microsteps=100,.max_pending=32,.max_payload=128};
    tempo_runtime_t *r=tempo_runtime_new(plan,&config); CHECK(r);
    tempo_adapter_t a=adapter(m.continuous,periodic); CHECK_OK(tempo_runtime_bind(r,id,&a,&m));
    if (!numerical) {
        tempo_payload_t value={.type=TEMPO_TYPE_FLOAT64,.scalar.f64=2};
        CHECK_OK(tempo_runtime_inject(r,id,0,tempo_tag(6,0),&value));
        CHECK_OK(tempo_runtime_inject(r,id,0,tempo_tag(20,0),&value));
    }
    tempo_numerical_config_t nc={TEMPO_V2_INIT(tempo_numerical_config_t),.step=20,
        .step_control=adaptive?TEMPO_STEP_DOUBLING:TEMPO_STEP_FIXED,
        .min_step=2,.max_step=20,.max_retries=3,.error_absolute_tolerance=.01};
    tempo_hybrid_config_t hc={TEMPO_V2_INIT(tempo_hybrid_config_t),.numerical=nc,.max_boundary_retries=8};
    tempo_conservative_config_t cc={TEMPO_V2_INIT(tempo_conservative_config_t),.window=20,.stall_limit=4};
    tempo_activation_t tick={.participant=id,.period=2,.phase=0};
    tempo_periodic_config_t pc={TEMPO_V2_INIT(tempo_periodic_config_t),.activations=&tick,.count=1,
        .sample_phase=TEMPO_SAMPLE_BEFORE_INSTANT};
    const tempo_policy_t *policy=numerical?tempo_numerical_policy():hybrid?tempo_hybrid_policy():
        conservative?tempo_conservative_policy():periodic?tempo_periodic_policy():tempo_event_policy();
    const void *configuration=numerical?(void *)&nc:hybrid?(void *)&hc:conservative?(void *)&cc:periodic?(void *)&pc:NULL;
    CHECK_OK(tempo_runtime_set_limit(r,6)); CHECK_OK(tempo_runtime_start(r,policy,configuration));
    if (conservative) {
        tempo_time_request_t request={.request_id=7,.desired={20,0,0}};
        tempo_time_grant_t grant; tempo_step_result_t reached; tempo_progress_state_t clocks;
        CHECK_OK(tempo_runtime_request(r,id,&request)); CHECK_OK(tempo_runtime_grant(r,id,&grant));
        CHECK_U64(grant.allowed.time,6); CHECK(grant.phase==TEMPO_PRE_EVENT);
        CHECK(tempo_runtime_set_limit(r,12)==TEMPO_ERR_STATE); CHECK_U64(tempo_runtime_limit(r),6);
        CHECK_OK(tempo_runtime_advance(r,id,&grant,&reached));
        CHECK_OK(tempo_runtime_clocks(r,id,&clocks)); CHECK_U64(clocks.requested.desired.time,20);
        CHECK_U64(clocks.granted.allowed.time,6); CHECK_U64(clocks.reached.reached.time,6);
    }
    if (adaptive) {
        /* Hybrid discovery may take a bounded call before starting its trial. */
        for (unsigned i=0;i<10 && !tempo_runtime_trial(r);i++) CHECK(tempo_runtime_progress(r)==TEMPO_PROGRESSED);
        CHECK(tempo_runtime_trial(r)); CHECK(!tempo_runtime_at_limit(r));
        CHECK(tempo_runtime_set_limit(r,12)==TEMPO_ERR_STATE); CHECK_U64(tempo_runtime_limit(r),6);
    }
    for (unsigned repeat=0;repeat<2;repeat++) {
        CHECK(tempo_runtime_run(r)==TEMPO_WAITING); CHECK(tempo_runtime_at_limit(r));
        CHECK_U64(tempo_runtime_configuration(r).end,20); CHECK_U64(tempo_runtime_limit(r),6);
        CHECK_U64(m.s.events,0); if (periodic) CHECK_U64(m.s.ticks,3);
        if (m.continuous) { CHECK_U64(m.s.time,6); CHECK(m.s.x==6); }
        if (!numerical) { const tempo_message_t *pending=tempo_runtime_peek(r); CHECK(pending); CHECK_U64(pending->receive.time,6); }
        for (unsigned i=0;i<5;i++) CHECK(tempo_runtime_progress(r)==TEMPO_WAITING);
        if (!repeat) {
            CHECK_OK(tempo_runtime_reset(r)); CHECK_U64(tempo_runtime_limit(r),6);
            CHECK(tempo_runtime_run(r)==TEMPO_WAITING); CHECK_U64(m.s.events,0);
        }
        CHECK_OK(tempo_runtime_set_limit(r,12));
        CHECK(tempo_runtime_run(r)==TEMPO_WAITING); CHECK(tempo_runtime_at_limit(r));
        if (!numerical) CHECK_U64(m.s.events,1);
        if (periodic) CHECK_U64(m.s.ticks,6);
        if (m.continuous) CHECK(m.s.x==(numerical?12:18));
        CHECK(tempo_runtime_set_limit(r,6)==TEMPO_ERR_STATE);
        CHECK(tempo_runtime_set_limit(r,5)==TEMPO_ERR_STATE); CHECK_U64(tempo_runtime_limit(r),12);
        CHECK(tempo_runtime_set_limit(r,21)==TEMPO_ERR_INVALID_ARG);
        CHECK_OK(tempo_runtime_set_limit(r,20)); CHECK(tempo_runtime_run(r)==TEMPO_COMPLETE);
        CHECK(tempo_runtime_at_limit(r)); if (m.continuous) CHECK(m.s.x==(numerical?20:34));
        if (!numerical) CHECK_U64(m.s.events,1); if (periodic) CHECK_U64(m.s.ticks,10);
        CHECK_U64(m.saves,m.releases);
        if (!repeat) { CHECK_OK(tempo_runtime_reset(r)); CHECK_OK(tempo_runtime_set_limit(r,6)); }
    }
    tempo_runtime_free(r); tempo_plan_free(plan); tempo_spec_free(spec);
}
int main(void)
{
    run_profile("event",false); run_profile("conservative",false); run_profile("periodic",false);
    run_profile("numerical",false); run_profile("numerical",true);
    run_profile("hybrid",false); run_profile("hybrid",true);
    return TEST_RESULT();
}
