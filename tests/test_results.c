#include "tempo/tempo.h"
#include "tempo_test.h"
#define OK(x) CHECK_I((x),TEMPO_OK)
#include "rollback_fixture.h"
static unsigned mode;
static int reaction(void *self,const tempo_message_t *m)
{
    model *p=self; int rc=event(self,m); if(rc<0) return rc;
    if(mode==1 && p->kind==0 && p->x==1) return tempo_report_result(p->ctx,TEMPO_MODEL_ASSERTION,42,"provisional failure",19);
    if(mode==2 && p->kind==2) { char text[]="done"; rc=tempo_report_result(p->ctx,TEMPO_MODEL_FINISHED,0,text,4); memset(text,'x',4); return rc; }
    if(mode==3 && p->kind==0 && p->x==11) return tempo_report_result(p->ctx,TEMPO_MODEL_ASSERTION,73,"final failure",13);
    if(mode==4 && p->kind==0 && p->x==1) { OK(tempo_report_result(p->ctx,TEMPO_MODEL_ASSERTION,42,"ignored",7)); return TEMPO_ERR_IO; }
    if(mode==5 && p->kind==0) { tempo_report_result(p->ctx,TEMPO_MODEL_ASSERTION,42,"oversize",129); return TEMPO_OK; }
    if(mode==6 && p->kind==0) { OK(tempo_report_result(p->ctx,TEMPO_MODEL_FINISHED,0,"first",5)); tempo_report_result(p->ctx,TEMPO_MODEL_FINISHED,0,"second",6); return TEMPO_OK; }
    if(mode==7 && p->kind==0) return tempo_report_result(p->ctx,TEMPO_MODEL_FINISHED,0,"B done",6);
    if(mode==8 && p->kind==0) { OK(tempo_report_result(p->ctx,TEMPO_MODEL_FINISHED,0,"done",4)); tempo_payload_t v={.type=TEMPO_TYPE_INT64}; tempo_emit(p->ctx,0,m->receive,&v); return TEMPO_OK; }
    return TEMPO_OK;
}
static tempo_runtime_t *setup(const char *policy_name,bool held,bool trace,tempo_plan_t **plan_out,model *models,tempo_timewarp_stats_t *stats)
{
    tempo_plan_t *plan=rollback_plan(policy_name); *plan_out=plan;
    tempo_runtime_config_t cfg={TEMPO_V2_INIT(tempo_runtime_config_t),.end=20,.work_budget=1,.max_microsteps=32,.max_payload=128,.max_pending=128,.diagnostic_capacity=trace?128:0};
    tempo_runtime_t *r=tempo_runtime_new(plan,&cfg); CHECK(r); tempo_adapter_t a=adapter;
    a.capabilities.features|=TEMPO_FEATURE_MODEL_RESULTS; a.event=reaction;
    for(unsigned i=0;i<3;i++) { models[i].kind=i; OK(tempo_runtime_bind(r,i,&a,&models[i])); }
    tempo_payload_t value={.type=TEMPO_TYPE_INT64,.scalar.i64=0}; OK(tempo_runtime_inject(r,0,0,tempo_tag(10,0),&value));
    value.scalar.i64=10; OK(tempo_runtime_inject(r,0,0,tempo_tag(5,0),&value));
    tempo_timewarp_delay_t delay={.source=TEMPO_ID_ANY,.destination=0,.receive={5,0,0},.delay_turns=40};
    tempo_timewarp_config_t tw={TEMPO_V2_INIT(tempo_timewarp_config_t),.max_records=128,.max_frames=128,.max_bytes=1048576,.max_lead=20,.forward_batch=2,
        .delays=&delay,.delay_count=held?1:0,.duplicate_positive=1,.duplicate_negative=1,.statistics=stats};
    if(!strcmp(policy_name,"time_warp")) OK(tempo_runtime_start(r,tempo_timewarp_policy(),&tw));
    else OK(tempo_runtime_start(r,tempo_event_policy(),NULL));
    return r;
}
static void cleanup(tempo_runtime_t *r,tempo_plan_t *p,model *models)
{ tempo_runtime_free(r); for(unsigned i=0;i<3;i++) CHECK_I(models[i].saved,models[i].released); tempo_plan_free(p); }
static void false_assertion(void)
{
    for(unsigned trace=0;trace<2;trace++) {
        mode=1; model models[3]={0}; tempo_plan_t *plan; tempo_timewarp_stats_t stats={0};
        tempo_runtime_t *r=setup("time_warp",true,trace,&plan,models,&stats); bool suspended=false; int rc=TEMPO_PROGRESSED;
        for(unsigned i=0;i<500 && rc==TEMPO_PROGRESSED;i++) {
            rc=tempo_runtime_progress(r);
            if(models[0].x==1 && stats.turns<40) { suspended=true; CHECK_U64(tempo_runtime_result_count(r),0); CHECK(!*tempo_runtime_error(r)); }
        }
        CHECK(suspended); CHECK_I(rc,TEMPO_COMPLETE); CHECK_I(models[0].x,11); CHECK_I(models[2].x,22);
        CHECK_U64(tempo_runtime_result_count(r),0); CHECK(tempo_runtime_statistics(r).rollbacks>0); CHECK_U64(tempo_runtime_committed_count(r),4);
        if(trace) {
            size_t n=0; const tempo_observation_t *events=tempo_runtime_observations(r,&n); bool found=false;
            for(size_t i=0;i<n;i++) if(events[i].kind==TEMPO_OBS_MODEL_ASSERTION) { found=true; CHECK(events[i].trial!=0); }
            CHECK(found);
        }
        OK(tempo_runtime_reset(r)); CHECK_I(tempo_runtime_run(r),TEMPO_COMPLETE); CHECK_U64(tempo_runtime_result_count(r),0);
        cleanup(r,plan,models);
    }
}
static void provisional_finished(void)
{
    mode=2; model models[3]={0}; tempo_plan_t *plan; tempo_timewarp_stats_t stats={0};
    tempo_runtime_t *r=setup("time_warp",true,false,&plan,models,&stats); bool finished=false; int rc=TEMPO_PROGRESSED;
    for(unsigned i=0;i<500 && rc==TEMPO_PROGRESSED;i++) {
        rc=tempo_runtime_progress(r);
        if(models[2].x==2) { finished=true; CHECK_U64(tempo_runtime_result_count(r),0); }
    }
    CHECK(finished); CHECK_I(rc,TEMPO_COMPLETE); CHECK_I(models[2].x,22); CHECK_U64(tempo_runtime_result_count(r),1);
    const tempo_model_result_t *m=tempo_runtime_result(r,0); CHECK(m);
    if(m) { CHECK_I(m->kind,TEMPO_MODEL_FINISHED); CHECK_I(m->code,0); CHECK_U64(m->participant,2); CHECK_U64(m->order.tag.time,12); CHECK_STR(m->message,"done"); CHECK_U64(m->size,4); }
    CHECK(tempo_runtime_statistics(r).rollbacks>=3);
    OK(tempo_runtime_reset(r)); CHECK_U64(tempo_runtime_result_count(r),0); CHECK_I(tempo_runtime_run(r),TEMPO_COMPLETE); CHECK_U64(tempo_runtime_result_count(r),1);
    cleanup(r,plan,models);
}
static void true_assertion(void)
{
    for(unsigned optimistic=0;optimistic<2;optimistic++) {
        mode=3; model models[3]={0}; tempo_plan_t *plan; tempo_timewarp_stats_t stats={0};
        tempo_runtime_t *r=setup(optimistic?"time_warp":"event",optimistic,false,&plan,models,&stats);
        CHECK_I(tempo_runtime_run(r),TEMPO_ERR_PARTICIPANT); CHECK_U64(tempo_runtime_result_count(r),1);
        const tempo_model_result_t *m=tempo_runtime_result(r,0); CHECK(m); if(m) { CHECK_I(m->kind,TEMPO_MODEL_ASSERTION); CHECK_I(m->code,73); CHECK_STR(m->message,"final failure"); CHECK_U64(m->order.tag.time,10); }
        CHECK(strstr(tempo_runtime_error(r),"committed model assertion 73")); CHECK(strstr(tempo_runtime_error(r),"B"));
        CHECK_U64(tempo_runtime_committed_count(r),2); /* no future C/D output exposed */
        cleanup(r,plan,models);
    }
}
static void immediate_failures(void)
{
    const int expected[]={TEMPO_ERR_IO,TEMPO_ERR_OVERFLOW,TEMPO_ERR_DUPLICATE,TEMPO_ERR_STATE};
    const unsigned modes[]={4,5,6,8};
    for(unsigned i=0;i<4;i++) {
        mode=modes[i]; model models[3]={0}; tempo_plan_t *plan; tempo_timewarp_stats_t stats={0};
        tempo_runtime_t *r=setup("time_warp",true,false,&plan,models,&stats);
        CHECK_I(tempo_runtime_run(r),expected[i]); CHECK_U64(tempo_runtime_result_count(r),0); CHECK_U64(tempo_runtime_committed_count(r),0); CHECK(stats.turns<40);
        cleanup(r,plan,models);
    }
}
static void finished_input_contract(void)
{
    /* B reports FINISHED at 5 and subsequently receives the known input at 10.
     * This is a real model contract failure, never discarded silently. */
    mode=7; model models[3]={0}; tempo_plan_t *plan; tempo_timewarp_stats_t stats={0};
    tempo_runtime_t *r=setup("time_warp",false,false,&plan,models,&stats);
    CHECK_I(tempo_runtime_run(r),TEMPO_ERR_PARTICIPANT); CHECK_U64(tempo_runtime_result_count(r),1);
    CHECK(strstr(tempo_runtime_error(r),"FINISHED")); cleanup(r,plan,models);
}
static void unsupported_policy(void)
{
    mode=2; tempo_plan_t *plan=rollback_plan("conservative"); model models[3]={0};
    tempo_runtime_config_t cfg={TEMPO_V2_INIT(tempo_runtime_config_t),.end=20,.work_budget=1,.max_microsteps=32,.max_payload=128,.max_pending=128};
    tempo_runtime_t *r=tempo_runtime_new(plan,&cfg); CHECK(r); tempo_adapter_t a=adapter; a.capabilities.features|=TEMPO_FEATURE_MODEL_RESULTS; a.event=reaction;
    for(unsigned i=0;i<3;i++) { models[i].kind=i; OK(tempo_runtime_bind(r,i,&a,&models[i])); }
    tempo_conservative_config_t conservative={TEMPO_V2_INIT(tempo_conservative_config_t),.window=5,.stall_limit=4};
    CHECK_I(tempo_runtime_start(r,tempo_conservative_policy(),&conservative),TEMPO_ERR_UNSUPPORTED);
    CHECK(strstr(tempo_runtime_error(r),"MODEL_RESULTS")); CHECK(strstr(tempo_runtime_error(r),"B"));
    CHECK_U64(tempo_runtime_statistics(r).events,0); cleanup(r,plan,models);
}
static void unsupported_hierarchy(void)
{
    for(unsigned optimistic=0;optimistic<2;optimistic++) {
        model models[3]={0}; tempo_plan_t *child_plan; tempo_timewarp_stats_t stats={0}; mode=2;
        tempo_runtime_t *child=setup(optimistic?"time_warp":"event",false,false,&child_plan,models,&stats);
        tempo_plan_t *parent_plan=rollback_plan("event");
        tempo_runtime_config_t cfg={TEMPO_V2_INIT(tempo_runtime_config_t),.end=20,.work_budget=1,.max_microsteps=32,.max_payload=128,.max_pending=128};
        tempo_runtime_t *parent=tempo_runtime_new(parent_plan,&cfg); CHECK(parent);
        tempo_boundary_map_t map={0,0,0}; tempo_composite_config_t composite={TEMPO_V2_INIT(tempo_composite_config_t),.inputs=&map,.outputs=&map,.n_inputs=1,.n_outputs=1,.max_progress_calls=100};
        CHECK_I(tempo_event_composite_bind(parent,0,child,&composite),TEMPO_ERR_UNSUPPORTED);
        CHECK(strstr(tempo_runtime_error(parent),"commitment boundary")); CHECK(strstr(tempo_runtime_error(parent),"B"));
        CHECK_U64(tempo_runtime_statistics(child).events,0);
        tempo_runtime_free(parent); tempo_plan_free(parent_plan); cleanup(child,child_plan,models);
    }
}
int main(void) { RUN(false_assertion); RUN(provisional_finished); RUN(true_assertion); RUN(immediate_failures); RUN(finished_input_contract); RUN(unsupported_policy); RUN(unsupported_hierarchy); return TEST_RESULT(); }
