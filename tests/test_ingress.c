#include "tempo/tempo.h"
#include "tempo_test.h"
#define OK(call) CHECK_I((call),TEMPO_OK)
typedef struct { unsigned count; unsigned char codes[16]; tempo_tag_t tags[16]; } state;
typedef struct { const tempo_adapter_context_t *ctx; state s; unsigned saves,releases; bool seed; } model;
static int initial(void *self,const tempo_adapter_context_t *ctx,tempo_capabilities_v2_t *caps)
{
    model *m=self; m->ctx=ctx;
    if (!m->seed) return TEMPO_OK;
    unsigned char byte=50; tempo_payload_t value={.type=TEMPO_TYPE_BYTES,.size=1,.bytes=&byte};
    return tempo_schedule(ctx,0,tempo_tag(5,0),&value);
}
static int event(void *self,const tempo_message_t *message)
{
    model *m=self; CHECK(m->s.count<16); if (m->s.count>=16) return TEMPO_ERR_OVERFLOW;
    m->s.codes[m->s.count]=message->value.bytes[0]; m->s.tags[m->s.count++]=message->receive;
    return TEMPO_OK;
}
static int save(void *self,void **token,size_t *bytes)
{
    model *m=self; state *s=malloc(sizeof(*s)); if (!s) return TEMPO_ERR_NO_MEMORY;
    *s=m->s; *token=s; *bytes=sizeof(*s); m->saves++; return TEMPO_OK;
}
static int restore(void *self,const void *token) { ((model *)self)->s=*(const state *)token; return TEMPO_OK; }
static void release(void *self,void *token) { ((model *)self)->releases++; free(token); }
static int reset(void *self)
{
    model *m=self; memset(&m->s,0,sizeof(m->s)); return initial(m,m->ctx,NULL);
}
static const tempo_adapter_t adapter={TEMPO_V2_INIT(tempo_adapter_t),.name="ingress-counter",
    .capabilities={TEMPO_V2_INIT(tempo_capabilities_v2_t),.resolution=1,
        .features=TEMPO_FEATURE_EVENT|TEMPO_FEATURE_REGISTERED_WORK|TEMPO_FEATURE_RESTORE_COMPLETE|TEMPO_FEATURE_STAGED_EFFECTS|TEMPO_FEATURE_RESET},
    .initialize=initial,.event=event,.save_state=save,.restore_state=restore,.release_state=release,.reset=reset};
static tempo_runtime_t *make(model *m,tempo_plan_t **out,uint32_t limit,bool start)
{
    tempo_federation_spec_t *spec=tempo_spec_new(); uint32_t id;
    OK(tempo_spec_set_policy(spec,"event")); OK(tempo_spec_set_end_time(spec,10));
    OK(tempo_spec_add_participant(spec,"counter","counter",&id));
    OK(tempo_spec_add_port(spec,id,"timer",TEMPO_PORT_INPUT,TEMPO_TYPE_BYTES,16,NULL));
    OK(tempo_spec_add_port(spec,id,"boundary",TEMPO_PORT_INPUT,TEMPO_TYPE_BYTES,16,NULL));
    tempo_diagnostics_t diagnostic; *out=tempo_compile(spec,&diagnostic); CHECK(*out); tempo_spec_free(spec);
    tempo_runtime_config_t cfg={TEMPO_V2_INIT(tempo_runtime_config_t),.end=10,.work_budget=1,
        .max_microsteps=100,.max_payload=16,.max_pending=limit};
    tempo_runtime_t *r=tempo_runtime_new(*out,&cfg); CHECK(r);
    if (start) { OK(tempo_runtime_bind(r,0,&adapter,m)); OK(tempo_runtime_start(r,tempo_event_policy(),NULL)); }
    return r;
}
static tempo_message_t message(tempo_time_t time,unsigned char *byte)
{
    tempo_plan_t *plan; tempo_runtime_t *source=make(NULL,&plan,32,false);
    tempo_payload_t value={.type=TEMPO_TYPE_BYTES,.size=1,.bytes=byte};
    OK(tempo_runtime_inject(source,0,0,tempo_tag(time,0),&value));
    tempo_message_t copy=*tempo_runtime_peek(source); copy.value.bytes=byte;
    /* Source IDs belong to the source plan, not the destination plan. */
    copy.source=99; copy.cause=123;
    tempo_runtime_free(source); tempo_plan_free(plan); return copy;
}
static void retained_replay(void)
{
    model m={.seed=true}; tempo_plan_t *plan; tempo_runtime_t *r=make(&m,&plan,32,true);
    uint64_t epoch=tempo_runtime_epoch(r); tempo_scope_t *outer,*inner;
    OK(tempo_scope_begin(r,&outer)); CHECK(tempo_runtime_run(r)==TEMPO_COMPLETE); CHECK_U64(m.s.count,1);
    unsigned char a=30,b=70,c=20; tempo_message_t first=message(3,&a),last=message(7,&b),earlier=message(2,&c);
    CHECK(first.instance!=last.instance); CHECK(first.instance!=earlier.instance);
    OK(tempo_runtime_receive(r,epoch,0,1,&first)); OK(tempo_runtime_receive(r,epoch,0,1,&last));
    a=0; /* Copy ownership: mutate caller storage after receipt. */
    CHECK(tempo_runtime_pending_ingress(r)); CHECK(tempo_runtime_progress(r)==TEMPO_WAITING);
    CHECK(tempo_scope_accept(outer)==TEMPO_ERR_STATE); CHECK_U64(m.s.count,1);
    OK(tempo_scope_rewind(outer)); CHECK(!tempo_runtime_pending_ingress(r)); CHECK_U64(m.s.count,0);
    const tempo_message_t *pending=tempo_runtime_peek(r); CHECK(pending);
    CHECK_U64(pending->instance,first.instance); CHECK_U64(pending->cause,first.cause); CHECK_U64(pending->source,99);
    CHECK_U64(pending->destination_port,1); CHECK_I(tempo_tag_cmp(pending->production,first.production),0);
    CHECK_I(tempo_semantic_key_compare(&pending->order,&first.order),0); CHECK_U64(pending->value.bytes[0],30);
    CHECK(tempo_runtime_run(r)==TEMPO_COMPLETE); CHECK_U64(m.s.count,3);
    CHECK_U64(m.s.codes[0],30); CHECK_U64(m.s.codes[1],50); CHECK_U64(m.s.codes[2],70);
    CHECK_U64(tempo_runtime_committed_count(r),0); a=30;
    CHECK(tempo_runtime_receive(r,epoch,0,1,&first)==TEMPO_COORD_DUPLICATE); CHECK(!tempo_runtime_pending_ingress(r));
    OK(tempo_scope_rewind(outer)); CHECK(tempo_runtime_progress(r)==TEMPO_PROGRESSED); CHECK_U64(m.s.count,1);
    OK(tempo_scope_begin(r,&inner)); OK(tempo_runtime_receive(r,epoch,0,1,&earlier));
    CHECK(tempo_scope_rewind(inner)==TEMPO_ERR_TIME_REGRESSION); CHECK(tempo_runtime_pending_ingress(r));
    OK(tempo_scope_rewind(outer)); /* Explicit ancestor rewind invalidates inner. */
    CHECK(tempo_runtime_run(r)==TEMPO_COMPLETE); CHECK_U64(m.s.count,4);
    CHECK_U64(m.s.codes[0],20); CHECK_U64(m.s.codes[1],30); CHECK_U64(m.s.codes[2],50); CHECK_U64(m.s.codes[3],70);
    OK(tempo_scope_accept(outer)); CHECK_U64(tempo_runtime_committed_count(r),4);
    CHECK_U64(tempo_runtime_committed_event(r,1)->instance,first.instance);
    CHECK_U64(tempo_runtime_statistics(r).committed,4);
    OK(tempo_scope_begin(r,&outer)); CHECK(tempo_runtime_receive(r,epoch,0,1,&first)==TEMPO_COORD_DUPLICATE);
    OK(tempo_scope_accept(outer)); OK(tempo_runtime_reset(r));
    CHECK(tempo_runtime_epoch(r)!=epoch); CHECK(tempo_runtime_receive(r,epoch,0,1,&first)==TEMPO_COORD_STALE);
    CHECK_U64(tempo_runtime_statistics(r).state_bytes,0); CHECK_U64(m.saves,m.releases);
    tempo_runtime_free(r); tempo_plan_free(plan);
}
static void arrival_during_trial(void)
{
    model m={.seed=true}; tempo_plan_t *plan; tempo_runtime_t *r=make(&m,&plan,32,true);
    tempo_scope_t *scope; tempo_trial_t *trial; OK(tempo_scope_begin(r,&scope));
    OK(tempo_trial_begin(r,4,&trial)); OK(tempo_trial_idle(trial,0));
    unsigned char byte=30; tempo_message_t input=message(3,&byte);
    OK(tempo_runtime_receive(r,tempo_runtime_epoch(r),0,1,&input));
    CHECK(tempo_trial_accept(trial)==TEMPO_ERR_STATE); CHECK(tempo_runtime_progress(r)==TEMPO_WAITING);
    OK(tempo_scope_rewind(scope)); CHECK(!tempo_runtime_trial(r));
    CHECK(tempo_runtime_run(r)==TEMPO_COMPLETE); CHECK_U64(m.s.count,2); CHECK_U64(m.s.codes[0],30);
    OK(tempo_scope_accept(scope)); CHECK_U64(m.saves,m.releases);
    tempo_runtime_free(r); tempo_plan_free(plan);
}
static void identical_occurrences(void)
{
    model m={0}; tempo_plan_t *plan; tempo_runtime_t *r=make(&m,&plan,32,true);
    tempo_scope_t *scope; OK(tempo_scope_begin(r,&scope)); unsigned char byte=42;
    tempo_message_t a=message(3,&byte),b=message(3,&byte); b.order.emission++;
    OK(tempo_runtime_receive(r,tempo_runtime_epoch(r),0,1,&b));
    OK(tempo_runtime_receive(r,tempo_runtime_epoch(r),0,1,&a));
    OK(tempo_scope_rewind(scope)); CHECK_U64(tempo_runtime_peek(r)->instance,a.instance);
    CHECK(tempo_runtime_run(r)==TEMPO_COMPLETE); CHECK_U64(m.s.count,2);
    CHECK_U64(m.s.codes[0],42); CHECK_U64(m.s.codes[1],42); OK(tempo_scope_accept(scope));
    CHECK_U64(tempo_runtime_committed_event(r,0)->instance,a.instance);
    CHECK_U64(tempo_runtime_committed_event(r,1)->instance,b.instance);
    tempo_runtime_free(r); tempo_plan_free(plan);
}
static void same_time_straggler(bool microsteps)
{
    model m={0}; tempo_plan_t *plan; tempo_runtime_t *r=make(&m,&plan,32,true);
    tempo_scope_t *outer,*inner; OK(tempo_scope_begin(r,&outer)); unsigned char one=1,two=2;
    tempo_message_t a=message(3,&one),b=message(3,&two);
    if (microsteps) { a.receive.microstep=a.order.tag.microstep=2; b.receive.microstep=b.order.tag.microstep=1; }
    else { a.order.emission=10; b.order.emission=5; }
    OK(tempo_runtime_receive(r,tempo_runtime_epoch(r),0,1,&a)); OK(tempo_scope_rewind(outer));
    CHECK(tempo_runtime_run(r)==TEMPO_COMPLETE); OK(tempo_scope_begin(r,&inner));
    OK(tempo_runtime_receive(r,tempo_runtime_epoch(r),0,1,&b));
    CHECK(tempo_scope_rewind(inner)==TEMPO_ERR_TIME_REGRESSION); OK(tempo_scope_rewind(outer));
    CHECK(tempo_runtime_run(r)==TEMPO_COMPLETE); CHECK_U64(m.s.count,2);
    CHECK_U64(m.s.codes[0],2); CHECK_U64(m.s.codes[1],1); CHECK_U64(m.s.tags[0].time,3); CHECK_U64(m.s.tags[1].time,3);
    OK(tempo_scope_accept(outer)); tempo_runtime_free(r); tempo_plan_free(plan);
}
static void rejection(int variant)
{
    model m={0}; tempo_plan_t *plan; tempo_runtime_t *r=make(&m,&plan,variant==0?1:32,true);
    tempo_scope_t *scope; OK(tempo_scope_begin(r,&scope));
    unsigned char byte=30; tempo_message_t input=message(3,&byte),second=message(7,&byte);
    if (variant==0) { OK(tempo_runtime_receive(r,tempo_runtime_epoch(r),0,1,&input)); CHECK(tempo_runtime_receive(r,tempo_runtime_epoch(r),0,1,&second)==TEMPO_ERR_OVERFLOW); }
    if (variant==1) { OK(tempo_runtime_receive(r,tempo_runtime_epoch(r),0,1,&input)); byte=99; CHECK(tempo_runtime_receive(r,tempo_runtime_epoch(r),0,1,&input)==TEMPO_ERR_PARTICIPANT); }
    if (variant==2) { input.flags|=TEMPO_MESSAGE_PROVISIONAL; CHECK(tempo_runtime_receive(r,tempo_runtime_epoch(r),0,1,&input)==TEMPO_ERR_UNSUPPORTED); }
    if (variant==4) { OK(tempo_runtime_receive(r,tempo_runtime_epoch(r),0,1,&input)); second.receive=input.receive; second.order=input.order; second.production=input.production; CHECK(tempo_runtime_receive(r,tempo_runtime_epoch(r),0,1,&second)==TEMPO_ERR_PARTICIPANT); }
    if (variant==3) { input.order.tag.time++; CHECK(tempo_runtime_receive(r,tempo_runtime_epoch(r),0,1,&input)==TEMPO_ERR_PARTICIPANT); }
    tempo_runtime_free(r); CHECK_U64(m.saves,m.releases); tempo_plan_free(plan);
}
int main(void)
{
    retained_replay(); arrival_during_trial(); identical_occurrences(); same_time_straggler(false); same_time_straggler(true); for (int i=0;i<5;i++) rejection(i);
    return TEST_RESULT();
}
