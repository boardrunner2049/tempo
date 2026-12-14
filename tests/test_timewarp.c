#include "tempo/tempo.h"
#include "tempo_test.h"
#define OK(x) CHECK_I((x),TEMPO_OK)
#include "rollback_fixture.h"
typedef struct { tempo_semantic_key_t order; tempo_tag_t production; int64_t value; } semantic;
static semantic reference[4];
static tempo_runtime_t *runtime(tempo_plan_t *p,model *models,bool trace)
{
    tempo_runtime_config_t c={TEMPO_V2_INIT(tempo_runtime_config_t),.end=20,.work_budget=1,.max_microsteps=32,.max_payload=128,.max_pending=128,.diagnostic_capacity=trace?256:0};
    tempo_runtime_t *r=tempo_runtime_new(p,&c); CHECK(r);
    for(unsigned i=0;i<3;i++) { models[i].kind=i; OK(tempo_runtime_bind(r,i,&adapter,&models[i])); }
    tempo_payload_t value={.type=TEMPO_TYPE_INT64,.scalar.i64=0}; OK(tempo_runtime_inject(r,0,0,tempo_tag(10,0),&value));
    value.scalar.i64=10; OK(tempo_runtime_inject(r,0,0,tempo_tag(5,0),&value));
    /* Half-open end: this assignment would corrupt B if accidentally run. */
    value.scalar.i64=99; OK(tempo_runtime_inject(r,0,0,tempo_tag(20,0),&value));
    return r;
}
static tempo_timewarp_config_t configuration(tempo_timewarp_stats_t *statistics)
{
    return (tempo_timewarp_config_t){TEMPO_V2_INIT(tempo_timewarp_config_t),.max_records=256,.max_frames=256,.max_bytes=1048576,
        .max_lead=20,.forward_batch=4,.statistics=statistics};
}
static void event_reference(void)
{
    tempo_plan_t *p=rollback_plan("event"); model models[3]={0}; tempo_runtime_t *r=runtime(p,models,false);
    OK(tempo_runtime_start(r,tempo_event_policy(),NULL)); CHECK_I(tempo_runtime_run(r),TEMPO_COMPLETE);
    CHECK_U64(tempo_runtime_committed_count(r),4);
    for(size_t i=0;i<4;i++) { const tempo_message_t *m=tempo_runtime_committed_event(r,i); reference[i]=(semantic){m->order,m->production,m->value.scalar.i64}; }
    CHECK_I(models[0].x,11); CHECK_I(models[1].x,11); CHECK_I(models[2].x,22);
    tempo_runtime_free(r); tempo_plan_free(p);
}
static void run_case(unsigned variant,bool trace,bool reset_run)
{
    tempo_plan_t *p=rollback_plan("time_warp"); model models[3]={0}; tempo_runtime_t *r=runtime(p,models,trace);
    tempo_timewarp_stats_t stats={0}; tempo_timewarp_config_t c=configuration(&stats);
    tempo_timewarp_delay_t delays[]={
        {.source=TEMPO_ID_ANY,.destination=0,.receive={5,0,0},.delay_turns=30},
        {.source=0,.destination=1,.receive={11,0,0},.delay_turns=80},
        {.source=TEMPO_ID_ANY,.destination=TEMPO_ID_ANY,.receive={TEMPO_TIME_NEVER,0,0},.negative=1,.delay_turns=60}};
    c.delays=delays; c.delay_count=variant==1?2:1;
    if(variant==2) { delays[1]=delays[2]; c.delay_count=2; }
    uint32_t reverse[]={2,1,0}; if(variant>=2) { c.order=reverse; c.order_count=3; c.reverse_delivery=1; }
    if(variant) { c.duplicate_positive=2; c.duplicate_negative=2; }
    OK(tempo_runtime_start(r,tempo_timewarp_policy(),&c));
    for(unsigned repetition=0;repetition<(reset_run?2u:1u);repetition++) {
        bool provisional=false; size_t consumed=0; unsigned sink=0; int rc=TEMPO_PROGRESSED;
        for(unsigned turn=0;turn<1000 && rc==TEMPO_PROGRESSED;turn++) {
            rc=tempo_runtime_progress(r);
            if(models[0].x==1 && models[1].x==1 && models[2].x==2) {
                provisional=true; CHECK(tempo_tag_cmp(stats.gvt,tempo_tag(5,0))<=0);
                CHECK_U64(tempo_runtime_committed_count(r),0);
            }
            size_t n=tempo_runtime_committed_count(r);
            while(consumed<n) { const tempo_message_t *m=tempo_runtime_committed_event(r,consumed++);
                if(m->destination==2) { sink++; CHECK_I(m->value.scalar.i64,22); } }
        }
        if(rc!=TEMPO_COMPLETE) fprintf(stderr,"variant %u: %s\n",variant,tempo_runtime_error(r));
        CHECK_I(rc,TEMPO_COMPLETE); CHECK_I(models[0].x,11); CHECK_I(models[1].x,11); CHECK_I(models[2].x,22);
        CHECK_U64(sink,1); CHECK_U64(consumed,4);
        if(variant!=1) { CHECK(provisional); CHECK(tempo_runtime_statistics(r).rollbacks>=3); }
        else CHECK(stats.anti_before_positive>0);
        CHECK(stats.cancellations>0); CHECK_U64(tempo_runtime_statistics(r).cancellations,stats.cancellations);
        if(variant) CHECK(stats.duplicates>0);
        CHECK(stats.retired>0); CHECK(stats.peak_bytes<=c.max_bytes); CHECK(tempo_tag_cmp(stats.gvt,tempo_tag(20,0))>=0);
        for(size_t i=0;i<consumed && i<4;i++) {
            const tempo_message_t *m=tempo_runtime_committed_event(r,i);
            CHECK_I(tempo_semantic_key_compare(&m->order,&reference[i].order),0);
            CHECK_I(tempo_tag_cmp(m->production,reference[i].production),0); CHECK_I(m->value.scalar.i64,reference[i].value);
        }
        if(repetition+1<(reset_run?2u:1u)) { OK(tempo_runtime_reset(r)); CHECK_U64(tempo_runtime_epoch(r),2); }
    }
    tempo_runtime_free(r); for(unsigned i=0;i<3;i++) CHECK_I(models[i].saved,models[i].released); tempo_plan_free(p);
}
static void cascade(void) { run_case(0,false,false); run_case(0,true,true); run_case(1,false,false); run_case(2,false,false); run_case(3,false,false); }
static void limits(void)
{
    tempo_plan_t *p=rollback_plan("time_warp"); model models[3]={0}; tempo_runtime_t *r=runtime(p,models,false);
    tempo_timewarp_stats_t stats={0}; tempo_timewarp_config_t c=configuration(&stats);
    tempo_timewarp_delay_t hold={.source=TEMPO_ID_ANY,.destination=0,.receive={5,0,0},.delay_turns=30}; c.delays=&hold;c.delay_count=1;c.max_lead=1;
    OK(tempo_runtime_start(r,tempo_timewarp_policy(),&c)); CHECK_I(tempo_runtime_run(r),TEMPO_COMPLETE); CHECK(stats.lead_pauses>0); CHECK_I(models[2].x,22);
    tempo_runtime_free(r); memset(models,0,sizeof(models)); r=runtime(p,models,false); c=configuration(&stats); c.max_records=2;
    OK(tempo_runtime_start(r,tempo_timewarp_policy(),&c)); CHECK_I(tempo_runtime_run(r),TEMPO_ERR_OVERFLOW);
    CHECK_U64(tempo_runtime_committed_count(r),0); CHECK_U64(stats.gvt.time,0);
    tempo_runtime_free(r); tempo_plan_free(p);
}
static void prefix_reclamation(void)
{
    tempo_plan_t *p=rollback_plan("time_warp"); model models[3]={0}; tempo_runtime_t *r=runtime(p,models,false);
    tempo_payload_t prefix={.type=TEMPO_TYPE_INT64,.scalar.i64=7}; OK(tempo_runtime_inject(r,0,0,tempo_tag(2,0),&prefix));
    tempo_timewarp_stats_t stats={0}; tempo_timewarp_config_t c=configuration(&stats);
    tempo_timewarp_delay_t hold={.source=TEMPO_ID_ANY,.destination=0,.receive={5,0,0},.delay_turns=30}; c.delays=&hold;c.delay_count=1;
    OK(tempo_runtime_start(r,tempo_timewarp_policy(),&c)); bool reclaimed=false; int rc=TEMPO_PROGRESSED;
    for(unsigned i=0;i<500 && rc==TEMPO_PROGRESSED;i++) {
        rc=tempo_runtime_progress(r);
        if(models[0].x==8 && models[1].x==8 && models[2].x==16) {
            CHECK_U64(tempo_runtime_committed_count(r),1); CHECK_U64(tempo_runtime_committed_event(r,0)->receive.time,2);
            CHECK(stats.retired>0); CHECK_U64(stats.gvt.time,5); reclaimed=true;
        }
    }
    CHECK(reclaimed); CHECK_I(rc,TEMPO_COMPLETE); CHECK_U64(tempo_runtime_committed_count(r),5);
    CHECK_I(models[0].x,11); CHECK_I(models[1].x,11); CHECK_I(models[2].x,22); CHECK(tempo_runtime_statistics(r).rollbacks>=3);
    tempo_runtime_free(r); for(unsigned i=0;i<3;i++) CHECK_I(models[i].saved,models[i].released); tempo_plan_free(p);
}
static int timer_init(void *self,const tempo_adapter_context_t *ctx,tempo_capabilities_v2_t *caps)
{
    int rc=init(self,ctx,caps); model *m=self; if(rc<0 || m->kind) return rc;
    tempo_payload_t zero={.type=TEMPO_TYPE_INT64,.scalar.i64=0}; return tempo_schedule(ctx,0,tempo_tag(10,0),&zero);
}
static void equal_tag(void)
{
    for(unsigned reverse=0;reverse<2;reverse++) {
        tempo_plan_t *p=rollback_plan("time_warp"); model models[3]={0};
        tempo_runtime_config_t rcfg={TEMPO_V2_INIT(tempo_runtime_config_t),.end=20,.work_budget=1,.max_microsteps=32,.max_payload=128,.max_pending=128};
        tempo_runtime_t *r=tempo_runtime_new(p,&rcfg); CHECK(r); tempo_adapter_t a=adapter; a.initialize=timer_init;
        for(unsigned i=0;i<3;i++) { models[i].kind=i; OK(tempo_runtime_bind(r,i,&a,&models[i])); }
        tempo_payload_t ten={.type=TEMPO_TYPE_INT64,.scalar.i64=10}; OK(tempo_runtime_inject(r,0,0,tempo_tag(10,0),&ten));
        tempo_timewarp_stats_t stats={0}; tempo_timewarp_config_t c=configuration(&stats);
        tempo_timewarp_delay_t hold={.source=0,.destination=0,.receive={10,0,0},.delay_turns=30}; c.delays=&hold;c.delay_count=1;
        uint32_t order[]={2,1,0}; if(reverse) { c.order=order;c.order_count=3;c.reverse_delivery=1; }
        OK(tempo_runtime_start(r,tempo_timewarp_policy(),&c)); CHECK_I(tempo_runtime_run(r),TEMPO_COMPLETE);
        CHECK(tempo_runtime_statistics(r).rollbacks>0); CHECK_I(models[0].x,10); CHECK_I(models[1].x,1); CHECK_I(models[2].x,2);
        CHECK_U64(tempo_runtime_committed_count(r),4);
        const tempo_message_t *first=tempo_runtime_committed_event(r,0),*second=tempo_runtime_committed_event(r,1);
        CHECK_U64(first->receive.time,10); CHECK_U64(second->receive.time,10); CHECK_U64(first->receive.microstep,second->receive.microstep);
        CHECK(first->flags&TEMPO_MESSAGE_TIMER); CHECK_I(first->value.scalar.i64,0); CHECK_I(second->value.scalar.i64,10);
        CHECK(tempo_semantic_key_compare(&first->order,&second->order)<0);
        tempo_runtime_free(r); for(unsigned i=0;i<3;i++) CHECK_I(models[i].saved,models[i].released); tempo_plan_free(p);
    }
}
/* Timers created by provisional work are effects, not autonomous inputs that
 * may survive their generating event's cancellation. */
static int generated_timer_event(void *self,const tempo_message_t *message)
{
    model *p=self;
    if(p->kind || message->value.scalar.i64>0) return event(self,message);
    if(message->value.scalar.i64<0) {
        p->x=-(int)message->value.scalar.i64;
        tempo_payload_t value={.type=TEMPO_TYPE_INT64,.scalar.i64=p->x};
        return tempo_emit(p->ctx,0,message->receive,&value);
    }
    p->x++;
    tempo_payload_t timer={.type=TEMPO_TYPE_INT64,.scalar.i64=-p->x};
    return tempo_schedule(p->ctx,0,tempo_tag(message->receive.time+1,0),&timer);
}
static void generated_timers(void)
{
    semantic expected[5]={0};
    for(unsigned variant=0;variant<4;variant++) {
        tempo_plan_t *p=rollback_plan(variant?"time_warp":"event"); model models[3]={0};
        tempo_runtime_config_t cfg={TEMPO_V2_INIT(tempo_runtime_config_t),.end=20,.work_budget=1,
            .max_microsteps=32,.max_payload=128,.max_pending=128};
        tempo_runtime_t *r=tempo_runtime_new(p,&cfg); CHECK(r);
        tempo_adapter_t a=adapter; a.event=generated_timer_event;
        for(unsigned i=0;i<3;i++) { models[i].kind=i; OK(tempo_runtime_bind(r,i,&a,&models[i])); }
        tempo_payload_t value={.type=TEMPO_TYPE_INT64,.scalar.i64=0};
        OK(tempo_runtime_inject(r,0,0,tempo_tag(10,0),&value)); value.scalar.i64=10;
        OK(tempo_runtime_inject(r,0,0,tempo_tag(5,0),&value));
        tempo_timewarp_stats_t stats={0}; tempo_timewarp_config_t c=configuration(&stats);
        tempo_timewarp_delay_t delays[]={
            {.source=TEMPO_ID_ANY,.destination=0,.receive={5,0,0},.delay_turns=40},
            {.source=0,.destination=0,.receive={11,0,0},.delay_turns=80},
            {.source=TEMPO_ID_ANY,.destination=TEMPO_ID_ANY,.receive={TEMPO_TIME_NEVER,0,0},.negative=1,.delay_turns=60}};
        c.delays=delays; c.delay_count=variant==2?2:1;
        if(variant==3) { delays[1]=delays[2]; c.delay_count=2;c.reverse_delivery=1; }
        c.duplicate_positive=2;c.duplicate_negative=2;
        OK(tempo_runtime_start(r,variant?tempo_timewarp_policy():tempo_event_policy(),variant?&c:NULL));
        int rc=TEMPO_PROGRESSED; bool provisional=false;
        for(unsigned turn=0;turn<1500 && rc==TEMPO_PROGRESSED;turn++) {
            rc=tempo_runtime_progress(r);
            if(variant && !stats.cancellations && models[0].x==1 && models[1].x==1 && models[2].x==2) {
                provisional=true; CHECK(tempo_tag_cmp(stats.gvt,tempo_tag(5,0))<=0);
                CHECK_U64(tempo_runtime_committed_count(r),0);
            }
        }
        if(rc!=TEMPO_COMPLETE) fprintf(stderr,"timer variant %u: %s\n",variant,tempo_runtime_error(r));
        CHECK_I(rc,TEMPO_COMPLETE); CHECK_I(models[0].x,11); CHECK_I(models[1].x,11); CHECK_I(models[2].x,22);
        CHECK_U64(tempo_runtime_committed_count(r),5); unsigned timers=0;
        for(size_t i=0;i<5;i++) {
            const tempo_message_t *m=tempo_runtime_committed_event(r,i);
            if(!variant) expected[i]=(semantic){m->order,m->production,m->value.scalar.i64};
            else { CHECK_I(tempo_semantic_key_compare(&m->order,&expected[i].order),0);
                CHECK_I(tempo_tag_cmp(m->production,expected[i].production),0); CHECK_I(m->value.scalar.i64,expected[i].value); }
            if(m->flags&TEMPO_MESSAGE_TIMER) { timers++; CHECK_I(m->value.scalar.i64,-11); CHECK_U64(m->receive.time,11); }
        }
        CHECK_U64(timers,1);
        if(variant==2) CHECK(stats.anti_before_positive>0);
        else if(variant) { CHECK(provisional); CHECK(tempo_runtime_statistics(r).rollbacks>=3); }
        tempo_runtime_free(r); for(unsigned i=0;i<3;i++) CHECK_I(models[i].saved,models[i].released); tempo_plan_free(p);
    }
}
static void memory_limit(void)
{
    tempo_plan_t *p=rollback_plan("time_warp"); model models[3]={0}; tempo_runtime_t *r=runtime(p,models,false);
    tempo_timewarp_stats_t stats={0}; tempo_timewarp_config_t c=configuration(&stats); c.max_bytes=4096; c.duplicate_positive=8;c.duplicate_negative=8;
    tempo_timewarp_delay_t hold={.source=TEMPO_ID_ANY,.destination=0,.receive={5,0,0},.delay_turns=100}; c.delays=&hold;c.delay_count=1;
    OK(tempo_runtime_start(r,tempo_timewarp_policy(),&c)); CHECK_I(tempo_runtime_run(r),TEMPO_ERR_OVERFLOW);
    CHECK_U64(tempo_runtime_committed_count(r),0); CHECK(tempo_tag_cmp(stats.gvt,tempo_tag(5,0))<=0);
    tempo_runtime_free(r); for(unsigned i=0;i<3;i++) CHECK_I(models[i].saved,models[i].released); tempo_plan_free(p);
}
static void unsupported_capabilities(void)
{
    tempo_plan_t *p=rollback_plan("time_warp");
    tempo_runtime_config_t config={TEMPO_V2_INIT(tempo_runtime_config_t),.end=20,.work_budget=1,.max_microsteps=32,.max_payload=128,.max_pending=128};
    tempo_runtime_t *r=tempo_runtime_new(p,&config); CHECK(r); model models[3]={0}; tempo_adapter_t unsafe=adapter;
    unsafe.capabilities.features&=~TEMPO_FEATURE_STAGED_EFFECTS;
    for(unsigned i=0;i<3;i++) { models[i].kind=i; OK(tempo_runtime_bind(r,i,i?&adapter:&unsafe,&models[i])); }
    tempo_timewarp_stats_t statistics={0}; tempo_timewarp_config_t c=configuration(&statistics);
    CHECK_I(tempo_runtime_start(r,tempo_timewarp_policy(),&c),TEMPO_ERR_UNSUPPORTED);
    CHECK(strstr(tempo_runtime_error(r),"B")); CHECK(strstr(tempo_runtime_error(r),"STAGED_EFFECTS")); CHECK(!models[0].ctx);
    tempo_runtime_free(r); tempo_plan_free(p);
}
int main(void) { RUN(event_reference); RUN(cascade); RUN(limits); RUN(prefix_reclamation); RUN(equal_tag); RUN(generated_timers); RUN(memory_limit); RUN(unsupported_capabilities); return TEST_RESULT(); }
