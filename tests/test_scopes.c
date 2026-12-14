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
    if (m->s.events==1) {
        tempo_payload_t value={.type=TEMPO_TYPE_FLOAT64,.scalar.f64=3};
        return tempo_schedule(m->ctx,0,tempo_tag(7,0),&value);
    }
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
static void replay_profile(const char *name,bool adaptive)
{
    bool numerical=!strcmp(name,"numerical"), hybrid=!strcmp(name,"hybrid");
    model m={.continuous=numerical||hybrid};
    tempo_federation_spec_t *spec=tempo_spec_new(); CHECK(spec);
    CHECK_OK(tempo_spec_set_policy(spec,name)); CHECK_OK(tempo_spec_set_end_time(spec,10));
    uint32_t id; CHECK_OK(tempo_spec_add_participant(spec,"model","restorable-model",&id));
    CHECK_OK(tempo_spec_add_port(spec,id,"in",TEMPO_PORT_INPUT,TEMPO_TYPE_FLOAT64,0,NULL));
    CHECK_OK(tempo_spec_add_port(spec,id,"out",TEMPO_PORT_OUTPUT,TEMPO_TYPE_FLOAT64,0,NULL));
    tempo_diagnostics_t diagnostic; tempo_plan_t *plan=tempo_compile(spec,&diagnostic); CHECK(plan);
    tempo_runtime_config_t config={TEMPO_V2_INIT(tempo_runtime_config_t),.end=10,.work_budget=1,
        .max_microsteps=100,.max_pending=32,.max_payload=128,.diagnostic_capacity=4096};
    tempo_runtime_t *r=tempo_runtime_new(plan,&config); CHECK(r);
    tempo_adapter_t a=adapter(m.continuous,false); CHECK_OK(tempo_runtime_bind(r,id,&a,&m));
    if (!numerical) {
        tempo_payload_t value={.type=TEMPO_TYPE_FLOAT64,.scalar.f64=2};
        CHECK_OK(tempo_runtime_inject(r,id,0,tempo_tag(3,0),&value));
    }
    tempo_numerical_config_t nc={TEMPO_V2_INIT(tempo_numerical_config_t),.step=2,
        .step_control=adaptive?TEMPO_STEP_DOUBLING:TEMPO_STEP_FIXED,
        .min_step=2,.max_step=2,.max_retries=3,.error_absolute_tolerance=.01};
    tempo_hybrid_config_t hc={TEMPO_V2_INIT(tempo_hybrid_config_t),.numerical=nc,.max_boundary_retries=8};
    CHECK_OK(tempo_runtime_start(r,numerical?tempo_numerical_policy():hybrid?tempo_hybrid_policy():tempo_event_policy(),
        numerical?(void *)&nc:hybrid?(void *)&hc:NULL));
    if (!m.continuous) {
        tempo_scope_t *levels[64],*extra=NULL;
        for (unsigned i=0;i<64;i++) CHECK_OK(tempo_scope_begin(r,&levels[i]));
        CHECK(tempo_scope_begin(r,&extra)==TEMPO_ERR_OVERFLOW); CHECK(!extra);
        for (unsigned i=64;i>0;i--) CHECK_OK(tempo_scope_discard(levels[i-1]));
        CHECK_U64(tempo_runtime_statistics(r).state_bytes,0);
    }
    CHECK_OK(tempo_runtime_set_limit(r,4));
    tempo_scope_t *outer=NULL,*inner=NULL;
    CHECK_OK(tempo_scope_begin(r,&outer)); CHECK(outer);
    if (adaptive) {
        CHECK(tempo_runtime_progress(r)==TEMPO_PROGRESSED); CHECK(tempo_runtime_trial(r));
        CHECK(tempo_scope_accept(outer)==TEMPO_ERR_STATE);
        CHECK_OK(tempo_scope_rewind(outer)); CHECK(!tempo_runtime_trial(r)); CHECK(m.s.x==0);
    }
    CHECK(tempo_runtime_run(r)==TEMPO_WAITING);
    CHECK_U64(tempo_runtime_committed_count(r),0); CHECK(!tempo_runtime_committed_event(r,0));
    tempo_progress_state_t clock; CHECK_OK(tempo_runtime_clocks(r,id,&clock)); CHECK_U64(clock.committed.time,0);
    tempo_message_t original={0};
    if (!numerical) { CHECK_U64(m.s.events,1); original=*tempo_runtime_peek(r); CHECK_U64(original.receive.time,7); }
    CHECK_OK(tempo_scope_rewind(outer)); CHECK_U64(m.s.time,0); CHECK_U64(m.s.events,0); CHECK(m.s.x==0);
    CHECK(tempo_runtime_run(r)==TEMPO_WAITING);
    if (!numerical) {
        const tempo_message_t *replacement=tempo_runtime_peek(r); CHECK(replacement);
        CHECK(replacement->instance!=original.instance); CHECK(replacement->origin_sequence>original.origin_sequence);
        CHECK_I(tempo_semantic_key_compare(&replacement->order,&original.order),0);
    }
    CHECK_OK(tempo_scope_begin(r,&inner)); CHECK_OK(tempo_runtime_set_limit(r,8));
    CHECK(tempo_runtime_run(r)==TEMPO_WAITING); CHECK_U64(tempo_runtime_committed_count(r),0);
    CHECK(tempo_scope_accept(outer)==TEMPO_ERR_STATE);
    CHECK_OK(tempo_scope_rewind(inner)); CHECK_U64(tempo_runtime_limit(r),4);
    if (!numerical) CHECK_U64(m.s.events,1);
    CHECK_OK(tempo_runtime_set_limit(r,8)); CHECK(tempo_runtime_run(r)==TEMPO_WAITING);
    CHECK_OK(tempo_scope_accept(inner)); CHECK_U64(tempo_runtime_committed_count(r),0);
    CHECK_OK(tempo_runtime_set_limit(r,10)); CHECK(tempo_runtime_run(r)==TEMPO_COMPLETE);
    CHECK_OK(tempo_scope_discard(outer)); CHECK_U64(m.s.time,0); CHECK_U64(tempo_runtime_limit(r),4);
    CHECK_U64(tempo_runtime_statistics(r).state_bytes,0);
    /* Accepted locally through end is replayable; finished director state was restored. */
    CHECK_OK(tempo_scope_begin(r,&outer)); CHECK_OK(tempo_runtime_set_limit(r,10));
    CHECK(tempo_runtime_run(r)==TEMPO_COMPLETE); CHECK_U64(tempo_runtime_committed_count(r),0);
    CHECK_OK(tempo_scope_accept(outer));
    CHECK_U64(tempo_runtime_committed_count(r),numerical?0:2);
    if (!numerical) {
        CHECK_U64(m.s.events,2); CHECK_U64(tempo_runtime_statistics(r).committed,2);
        for (size_t i=0;i<2;i++) CHECK(!(tempo_runtime_committed_event(r,i)->flags&TEMPO_MESSAGE_PROVISIONAL));
    }
    if (m.continuous) CHECK(m.s.x==(numerical?10:20));
    CHECK_OK(tempo_runtime_clocks(r,id,&clock)); CHECK_U64(clock.committed.time,m.s.time);
    CHECK_U64(tempo_runtime_statistics(r).state_bytes,0); CHECK_U64(m.saves,m.releases);
    CHECK_OK(tempo_runtime_reset(r)); CHECK_OK(tempo_scope_begin(r,&outer));
    CHECK_OK(tempo_runtime_reset(r)); CHECK_U64(m.saves,m.releases); CHECK_U64(tempo_runtime_statistics(r).state_bytes,0);
    /* Destroy owns cleanup of an abandoned scope, including policy tokens. */
    CHECK_OK(tempo_scope_begin(r,&outer));
    if (adaptive) { CHECK(tempo_runtime_progress(r)==TEMPO_PROGRESSED); CHECK(tempo_runtime_trial(r)); }
    tempo_runtime_free(r); CHECK_U64(m.saves,m.releases);
    tempo_plan_free(plan); tempo_spec_free(spec);
}
static void unsupported_scope(bool missing_model)
{
    model m={0}; tempo_federation_spec_t *spec=tempo_spec_new(); uint32_t id;
    CHECK_OK(tempo_spec_set_policy(spec,"external")); CHECK_OK(tempo_spec_set_end_time(spec,10));
    CHECK_OK(tempo_spec_add_participant(spec,"incomplete-child","model",&id));
    CHECK_OK(tempo_spec_add_port(spec,id,"out",TEMPO_PORT_OUTPUT,TEMPO_TYPE_FLOAT64,0,NULL));
    tempo_diagnostics_t diagnostic; tempo_plan_t *plan=tempo_compile(spec,&diagnostic); CHECK(plan);
    tempo_runtime_config_t config={TEMPO_V2_INIT(tempo_runtime_config_t),.end=10,.work_budget=1,
        .max_microsteps=10,.max_pending=10,.max_payload=64};
    tempo_runtime_t *r=tempo_runtime_new(plan,&config); CHECK(r);
    tempo_adapter_t a=adapter(false,false);
    tempo_policy_t policy=*tempo_event_policy();
    if (missing_model) a.capabilities.features&=~TEMPO_FEATURE_RESTORE_COMPLETE;
    else { policy.save_state=NULL; policy.restore_state=NULL; policy.release_state=NULL; }
    CHECK_OK(tempo_runtime_bind(r,id,&a,&m)); CHECK_OK(tempo_runtime_start(r,&policy,NULL));
    tempo_scope_t *scope=NULL; CHECK(tempo_scope_begin(r,&scope)==TEMPO_ERR_UNSUPPORTED); CHECK(!scope);
    CHECK(strstr(tempo_runtime_error(r),missing_model?"incomplete-child":"policy 'event'"));
    CHECK_U64(m.saves,0); CHECK_U64(tempo_runtime_statistics(r).state_bytes,0);
    tempo_runtime_free(r); tempo_plan_free(plan); tempo_spec_free(spec);
}
int main(void)
{
    replay_profile("event",false); replay_profile("numerical",false);
    replay_profile("numerical",true); replay_profile("hybrid",false);
    unsupported_scope(true); unsupported_scope(false);
    return TEST_RESULT();
}
