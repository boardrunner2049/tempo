#include "tempo/tempo.h"
#include "tempo_test.h"
#define OK(x) CHECK_I((x),TEMPO_OK)
typedef struct { const tempo_adapter_context_t *ctx; int kind,x,saved,released; } model;
static int init(void *self,const tempo_adapter_context_t *ctx,tempo_capabilities_v2_t *caps)
{ ((model *)self)->ctx=ctx; return TEMPO_OK; }
static int event(void *self,const tempo_message_t *m)
{
    model *p=self; int value=(int)m->value.scalar.i64;
    if(p->kind==0 && value) { p->x=value; return TEMPO_OK; }
    p->x=p->kind==0?p->x+1:value;
    if(p->kind==2) return TEMPO_OK;
    tempo_payload_t output={.type=TEMPO_TYPE_INT64,.scalar.i64=p->x*(p->kind==1?2:1)};
    return tempo_emit(p->ctx,0,m->receive,&output);
}
static int save(void *self,void **token,size_t *bytes)
{ model *p=self; int *x=malloc(sizeof(*x)); if(!x) return TEMPO_ERR_NO_MEMORY; *x=p->x; *token=x; *bytes=sizeof(*x); p->saved++; return TEMPO_OK; }
static int model_reset(void *self) { ((model *)self)->x=0; return TEMPO_OK; }
static int restore(void *self,const void *token) { ((model *)self)->x=*(const int *)token; return TEMPO_OK; }
static void release(void *self,void *token) { ((model *)self)->released++; free(token); }
static tempo_adapter_t adapter={TEMPO_V2_INIT(tempo_adapter_t),.name="cascade",
    .capabilities={TEMPO_V2_INIT(tempo_capabilities_v2_t),.resolution=1,.features=TEMPO_FEATURE_EVENT|TEMPO_FEATURE_REGISTERED_WORK|TEMPO_FEATURE_RESTORE_COMPLETE|TEMPO_FEATURE_REPLAYABLE|TEMPO_FEATURE_STAGED_EFFECTS|TEMPO_FEATURE_RESET},
    .initialize=init,.event=event,.reset=model_reset,.save_state=save,.restore_state=restore,.release_state=release};
static tempo_speculation_config_t config={TEMPO_V2_INIT(tempo_speculation_config_t),.max_records=64,.max_bytes=1048576};
static int requirements(const void *cfg,tempo_policy_requirements_t *out)
{ *out=(tempo_policy_requirements_t){TEMPO_V2_INIT(tempo_policy_requirements_t),.participant_features=adapter.capabilities.features,.communication_kinds=1u<<TEMPO_COMM_EVENT}; return TEMPO_OK; }
static int validate(tempo_runtime_t *r,const void *cfg) { return TEMPO_OK; }
static int create(tempo_runtime_t *r,const void *cfg,void **state) { *state=r; return tempo_speculation_enable(r,&config); }
static int progress(void *state,uint32_t budget) { return TEMPO_WAITING; }
static int reset(void *state) { return tempo_speculation_enable(state,&config); }
static void destroy(void *state) { }
static tempo_policy_t policy={TEMPO_V2_INIT(tempo_policy_t),.name="history-test",.describe_requirements=requirements,.validate=validate,.create=create,.progress=progress,.reset=reset,.destroy=destroy};
static tempo_plan_t *plan(void)
{
    tempo_federation_spec_t *s=tempo_spec_new(); OK(tempo_spec_set_policy(s,"external")); OK(tempo_spec_set_end_time(s,20));
    const char *names[]={"B","C","D"};
    for(unsigned i=0;i<3;i++) { uint32_t id; OK(tempo_spec_add_participant(s,names[i],"fixture",&id));
        OK(tempo_spec_add_port(s,id,"in",TEMPO_PORT_INPUT,TEMPO_TYPE_INT64,0,NULL));
        OK(tempo_spec_add_port(s,id,"out",TEMPO_PORT_OUTPUT,TEMPO_TYPE_INT64,0,NULL)); }
    tempo_connection_config_t link={TEMPO_V2_INIT(tempo_connection_config_t),.kind=TEMPO_COMM_EVENT,.delay=1};
    OK(tempo_spec_connect(s,"B.out","C.in",&link,NULL)); OK(tempo_spec_connect(s,"C.out","D.in",&link,NULL));
    tempo_plan_t *p=tempo_compile(s,NULL); CHECK(p); tempo_spec_free(s); return p;
}
static tempo_runtime_t *runtime(tempo_plan_t *plan,model *models,bool trace)
{
    tempo_runtime_config_t cfg={TEMPO_V2_INIT(tempo_runtime_config_t),.end=20,.work_budget=4,.max_microsteps=16,.max_payload=128,.max_pending=64,.diagnostic_capacity=trace?64:0};
    tempo_runtime_t *r=tempo_runtime_new(plan,&cfg); CHECK(r);
    for(unsigned i=0;i<3;i++) { models[i].kind=i; OK(tempo_runtime_bind(r,i,&adapter,&models[i])); }
    tempo_payload_t value={.type=TEMPO_TYPE_INT64,.scalar.i64=0}; OK(tempo_runtime_inject(r,0,0,tempo_tag(10,0),&value));
    value.scalar.i64=10; OK(tempo_runtime_inject(r,0,0,tempo_tag(5,0),&value));
    OK(tempo_runtime_start(r,&policy,NULL)); return r;
}
static tempo_execution_t *execute(tempo_runtime_t *r,const tempo_message_t *m)
{ tempo_execution_t *e=NULL; OK(tempo_speculation_execute(r,m,&e)); CHECK(e); return e; }
static void cascade(bool trace)
{
    tempo_plan_t *p=plan(); model models[3]={0}; tempo_runtime_t *r=runtime(p,models,trace);
    tempo_message_t *early=NULL,*later=NULL; OK(tempo_speculation_take_initial(r,&early)); OK(tempo_speculation_take_initial(r,&later));
    CHECK_U64(early->receive.time,5); CHECK_U64(later->receive.time,10);
    tempo_execution_t *b=execute(r,later),*c=execute(r,tempo_execution_effect(b,0)),*d=execute(r,tempo_execution_effect(c,0));
    CHECK_I(models[0].x,1); CHECK_I(models[1].x,1); CHECK_I(models[2].x,2); CHECK_U64(tempo_runtime_committed_count(r),0);
    CHECK_I(tempo_execution_release(b),TEMPO_ERR_STATE);
    tempo_message_t old=*tempo_execution_effect(b,0);
    OK(tempo_speculation_commit(r,tempo_tag(5,0))); CHECK_U64(tempo_runtime_committed_count(r),0);
    tempo_execution_t *bad=NULL; CHECK_I(tempo_speculation_execute(r,early,&bad),TEMPO_ERR_TIME_REGRESSION); CHECK(!bad);
    OK(tempo_speculation_rollback(b)); CHECK_I(models[0].x,0); CHECK_I(models[1].x,1);
    CHECK_I(tempo_speculation_commit(r,tempo_tag(5,0)),TEMPO_ERR_STATE);
    /* Simulate cancellation delivery to receivers. Their retained inputs are
     * independent of the producer's snapshot and remain owned until retirement. */
    OK(tempo_speculation_rollback(c)); OK(tempo_speculation_rollback(d));
    OK(tempo_execution_release(b)); OK(tempo_execution_release(c)); OK(tempo_execution_release(d));
    tempo_execution_t *first=execute(r,early); b=execute(r,later);
    const tempo_message_t *replacement=tempo_execution_effect(b,0);
    CHECK(replacement->instance!=old.instance); CHECK_I(tempo_semantic_key_compare(&replacement->order,&old.order),0);
    CHECK_U64(replacement->origin_sequence,old.origin_sequence+1);
    c=execute(r,replacement); d=execute(r,tempo_execution_effect(c,0));
    CHECK_I(models[0].x,11); CHECK_I(models[1].x,11); CHECK_I(models[2].x,22);
    /* Commit/reclaim the prefix, then restore the earliest uncommitted work.
     * Its checkpoint's local clock precedes GVT and must remain usable. */
    OK(tempo_speculation_commit(r,tempo_tag(10,0))); CHECK_U64(tempo_runtime_committed_count(r),1);
    OK(tempo_execution_release(first)); OK(tempo_speculation_rollback(b)); CHECK_I(models[0].x,10);
    tempo_progress_state_t clock; OK(tempo_runtime_clocks(r,0,&clock)); CHECK_U64(clock.committed.time,5);
    OK(tempo_speculation_rollback(c)); OK(tempo_speculation_rollback(d));
    OK(tempo_execution_release(b)); OK(tempo_execution_release(c)); OK(tempo_execution_release(d));
    b=execute(r,later); c=execute(r,tempo_execution_effect(b,0)); d=execute(r,tempo_execution_effect(c,0));
    OK(tempo_speculation_commit(r,tempo_tag(TEMPO_TIME_NEVER,0)));
    CHECK_U64(tempo_runtime_committed_count(r),4); unsigned sink=0;
    for(size_t i=0;i<4;i++) { const tempo_message_t *m=tempo_runtime_committed_event(r,i); CHECK(!(m->flags&TEMPO_MESSAGE_PROVISIONAL));
        if(i) CHECK(tempo_semantic_key_compare(&tempo_runtime_committed_event(r,i-1)->order,&m->order)<0);
        if(m->destination==2) { sink++; CHECK_I(m->value.scalar.i64,22); } }
    CHECK_U64(sink,1); CHECK_I(tempo_speculation_rollback(b),TEMPO_ERR_STATE);
    OK(tempo_execution_release(b)); OK(tempo_execution_release(c)); OK(tempo_execution_release(d));
    CHECK_U64(tempo_runtime_statistics(r).rollbacks,6);
    if(trace) {
        size_t n=0; const tempo_observation_t *observations=tempo_runtime_observations(r,&n); bool found=false;
        for(size_t i=0;i<n;i++) if(observations[i].kind==TEMPO_OBS_EVENT) { CHECK(observations[i].trial!=0); found=true; }
        CHECK(found);
    }
    tempo_message_release(early); tempo_message_release(later); tempo_runtime_free(r);
    for(unsigned i=0;i<3;i++) CHECK_I(models[i].saved,models[i].released);
    tempo_plan_free(p);
}
static void replay(void) { cascade(false); cascade(true); }
static void limits(void)
{
    tempo_plan_t *p=plan(); model models[3]={0}; config.max_records=1;
    tempo_runtime_t *r=runtime(p,models,false); tempo_message_t *m=NULL,*n=NULL;
    OK(tempo_speculation_take_initial(r,&m)); OK(tempo_speculation_take_initial(r,&n)); execute(r,m);
    tempo_execution_t *e=NULL; CHECK_I(tempo_speculation_execute(r,n,&e),TEMPO_ERR_OVERFLOW); CHECK(!e);
    CHECK_U64(tempo_runtime_committed_count(r),0); CHECK_U64(tempo_speculation_frontier(r).time,0);
    tempo_message_release(m); tempo_message_release(n); tempo_runtime_free(r);
    CHECK_I(models[0].saved,models[0].released); config.max_records=64; tempo_plan_free(p);
}
static void same_tag_and_reset(void)
{
    tempo_plan_t *p=plan(); model models[3]={0}; tempo_runtime_t *r=runtime(p,models,false);
    CHECK_I(tempo_speculation_commit(r,tempo_tag(6,0)),TEMPO_WAITING);
    tempo_message_t *a=NULL,*b=NULL; OK(tempo_speculation_take_initial(r,&a)); OK(tempo_speculation_take_initial(r,&b));
    a->receive=a->production=a->order.tag=tempo_tag(10,0);
    CHECK(tempo_semantic_key_compare(&b->order,&a->order)<0);
    tempo_execution_t *later=execute(r,a),*out=NULL;
    CHECK_I(tempo_speculation_execute(r,b,&out),TEMPO_ERR_TIME_REGRESSION); CHECK(!out);
    OK(tempo_speculation_rollback(later)); OK(tempo_execution_release(later));
    tempo_execution_t *first=execute(r,b); later=execute(r,a); CHECK_I(models[0].x,10);
    OK(tempo_speculation_rollback(first)); CHECK_I(models[0].x,0);
    CHECK_I(tempo_execution_status(later),TEMPO_EXECUTION_UNDONE);
    OK(tempo_execution_release(first)); OK(tempo_execution_release(later));
    first=execute(r,b); uint64_t instance=tempo_execution_effect(first,0)->instance;
    OK(tempo_runtime_reset(r)); CHECK_I(models[0].x,0); CHECK_U64(tempo_runtime_epoch(r),2);
    CHECK_I(models[0].saved,models[0].released);
    tempo_message_t *next=NULL; OK(tempo_speculation_take_initial(r,&next)); CHECK_U64(next->epoch,2);
    tempo_message_release(next); OK(tempo_speculation_take_initial(r,&next)); first=execute(r,next);
    CHECK(tempo_execution_effect(first,0)->instance!=instance);
    tempo_message_release(a); tempo_message_release(b); tempo_message_release(next);
    tempo_runtime_free(r); CHECK_I(models[0].saved,models[0].released); tempo_plan_free(p);
}
static void malformed_and_memory(void)
{
    tempo_plan_t *p=plan(); model models[3]={0}; tempo_runtime_t *r=runtime(p,models,false);
    tempo_message_t *m=NULL; OK(tempo_speculation_take_initial(r,&m));
    tempo_message_t bad=*m; bad.value.size=1; tempo_execution_t *e=NULL;
    CHECK_I(tempo_speculation_execute(r,&bad,&e),TEMPO_ERR_PARTICIPANT); CHECK(!e); CHECK_I(models[0].saved,0);
    bad=*m; bad.receive=bad.order.tag=tempo_tag(20,0); CHECK_I(tempo_speculation_execute(r,&bad,&e),TEMPO_WAITING); CHECK(!e);
    tempo_message_release(m); tempo_runtime_free(r);
    memset(models,0,sizeof(models)); config.max_bytes=512; r=runtime(p,models,false);
    OK(tempo_speculation_take_initial(r,&m)); CHECK_I(tempo_speculation_execute(r,m,&e),TEMPO_ERR_OVERFLOW); CHECK(!e);
    CHECK_U64(tempo_speculation_frontier(r).time,0); CHECK_U64(tempo_runtime_committed_count(r),0);
    tempo_message_release(m); tempo_runtime_free(r); CHECK_I(models[0].saved,models[0].released);
    config.max_bytes=1048576; tempo_plan_free(p);
}
int main(void) { RUN(replay); RUN(limits); RUN(same_tag_and_reset); RUN(malformed_and_memory); return TEST_RESULT(); }
