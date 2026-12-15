/* Independent state/history oracles for the December correctness handoff. */
#include "tempo/tempo.h"
#include "tempo_test.h"
#define OK(x) CHECK_I((x),TEMPO_OK)
typedef struct { tempo_time_t at; double value; } sample;
typedef struct {
    const tempo_participant_context_t *ctx;
    tempo_time_t time; sample script[4],received[32]; unsigned count,index,n_received;
    double integral,gain; bool finish,repeat,predictive,triggered;
} model;
static int initialize(void *self,const tempo_participant_context_t *ctx) { ((model *)self)->ctx=ctx; return TEMPO_OK; }
static int advance(void *self,tempo_time_t target,tempo_advance_result_t *r)
{
    model *m=self; tempo_time_t next=m->index<m->count?m->script[m->index].at:TEMPO_TIME_NEVER;
    r->reason=TEMPO_TARGET_REACHED;
    if(m->repeat || next<=target) {
        target=m->repeat?m->time:next;
        m->ctx->outputs[0].scalar.f64=m->repeat?1:m->script[m->index++].value;
        m->ctx->outputs[0].generation++; r->reason=m->finish?TEMPO_FINISHED:TEMPO_EVENT;
    }
    if(m->ctx->n_inputs) m->integral+=(double)(target-m->time)*m->ctx->inputs[0].scalar.f64;
    m->time=target; r->reached_time=target; return TEMPO_OK;
}
static int changed(void *self,const uint32_t *slots,uint32_t n)
{
    model *m=self; if(!n) return TEMPO_OK;
    double value=m->ctx->inputs[0].scalar.f64;
    if(m->time || value) { CHECK(m->n_received<32); if(m->n_received<32) m->received[m->n_received++]=(sample){m->time,value}; }
    if(m->gain) m->ctx->outputs[0].scalar.f64=m->gain*value;
    if(m->predictive && value && !m->triggered) { m->script[0].at=m->time+100000;m->triggered=true; }
    return TEMPO_OK;
}
static tempo_time_t prediction(void *self) { model *m=self; return m->index<m->count?m->script[m->index].at:TEMPO_TIME_NEVER; }
static int reset(void *self) { model *m=self; m->time=0;m->index=0;m->n_received=0;m->integral=0;m->triggered=false;if(m->predictive)m->script[0].at=900000; return TEMPO_OK; }
static void destroy(void *self) { (void)self; }
static const tempo_participant_vtable_t vt={.type_name="repair",.initialize=initialize,.advance_to=advance,.inputs_changed=changed,.next_event_time=prediction,.reset=reset,.destroy=destroy};
typedef struct { unsigned from,to; tempo_time_t delay; } edge;
static void check_history(model *m,const sample *expected,unsigned count,tempo_time_t end)
{
    CHECK_U64(m->n_received,count); double integral=0,value=0; tempo_time_t last=0;
    for(unsigned i=0;i<count;i++) {
        integral+=(double)(expected[i].at-last)*value;last=expected[i].at;value=expected[i].value;
        if(i<m->n_received) { CHECK_U64(m->received[i].at,last);CHECK_F(m->received[i].value,value,0); }
    }
    integral+=(double)(end-last)*value;CHECK_F(m->integral,integral,.01);
}
static void scenario(unsigned mode,unsigned reverse,unsigned trace_mode)
{
    static uint64_t calls[12][2];
    const tempo_time_t end=2000000; model m[4]={0}; unsigned n=2; edge links[4]={{0,1,200000}}; unsigned ne=1;
    m[0].script[0]=(sample){300000,1};m[0].count=1;
    sample expected[4]={{500000,1}}; unsigned count=1,receiver=1;
    if(mode==0) { m[0].script[1]=(sample){700000,0};m[0].count=2;expected[1]=(sample){900000,0};count=2; }
    if(mode==1) { n=3;ne=2;links[1]=(edge){0,2,0}; }
    if(mode==2 || mode==3 || mode==8 || mode==9) { n=mode==2?4:3;receiver=n-1;ne=n-1;m[1].gain=2;
        links[0].delay=mode>=8?100000:0;links[1]=(edge){1,2,mode==3 || mode==9?200000:0};
        if(mode==2) { m[2].gain=3;links[2]=(edge){2,3,0}; }
        expected[0]=(sample){mode==3?500000:mode==8?400000:mode==9?600000:300000,mode==2?6:2}; }
    if(mode==4) { m[0].finish=true; }
    if(mode==5) { m[0].script[0].at=1800000;expected[0].at=end; }
    if(mode==6) { n=3;ne=2;receiver=2;links[0].delay=0;links[1]=(edge){1,2,0};m[1].predictive=true;m[1].script[0]=(sample){900000,2};m[1].count=1;expected[0]=(sample){400000,2}; }
    if(mode==7) { links[0].delay=0;expected[0].at=300000; }
    if(mode==10) { n=4;ne=2;receiver=2;m[0].script[0].at=800000;m[1].script[0]=(sample){300000,2};m[1].count=1;links[0]=(edge){0,2,200000};links[1]=(edge){1,3,200000};expected[0]=(sample){1000000,1}; }
    if(mode==11) { ne=2;links[1]=(edge){1,0,200000};m[0].gain=1;m[1].gain=.5;count=4;
        for(unsigned i=0;i<count;i++)expected[i]=(sample){500000+400000*i,1.0/(1u<<i)}; }
    tempo_federation_spec_t *spec=tempo_spec_new(); OK(tempo_spec_set_quantum(spec,1000000));OK(tempo_spec_set_end_time(spec,end));OK(tempo_spec_set_max_microsteps(spec,32));
    uint32_t ids[4];const char *names[]={"A","B","C","D"};
    for(unsigned j=0;j<n;j++) { unsigned i=reverse?n-1-j:j;OK(tempo_spec_add_participant(spec,names[i],"repair",&ids[i]));
        bool incoming=false;for(unsigned k=0;k<ne;k++)incoming|=links[k].to==i;
        if(incoming)OK(tempo_spec_add_port(spec,ids[i],"in",TEMPO_PORT_INPUT,TEMPO_TYPE_FLOAT64,0,NULL));
        OK(tempo_spec_add_port(spec,ids[i],"out",TEMPO_PORT_OUTPUT,TEMPO_TYPE_FLOAT64,0,NULL)); }
    for(unsigned i=0;i<ne;i++) { char src[16],dst[16];snprintf(src,sizeof(src),"%s.out",names[links[i].from]);snprintf(dst,sizeof(dst),"%s.in",names[links[i].to]);OK(tempo_spec_add_connection(spec,src,dst,links[i].delay,NULL)); }
    if(trace_mode==1) { tempo_subscription_t sub=tempo_subscription_all();sub.type=TEMPO_EV_ROUTE_DELIVER;OK(tempo_spec_subscribe(spec,&sub)); }
    tempo_plan_t *plan=tempo_compile(spec,NULL);CHECK(plan);tempo_scheduler_t *s=tempo_scheduler_new(plan);CHECK(s);
    tempo_trace_t *tr=tempo_trace_new(NULL);OK(tempo_scheduler_set_trace(s,tr));if(!trace_mode)tempo_trace_set_enabled(tr,false);
    for(unsigned i=0;i<n;i++) { tempo_capabilities_t caps={.flags=TEMPO_CAP_EARLY_RETURN|TEMPO_CAP_SAME_TIME_ITER|TEMPO_CAP_RESET};if(m[i].predictive)caps.flags|=TEMPO_CAP_AUTONOMOUS_BOUND;OK(tempo_scheduler_bind(s,ids[i],&vt,&m[i],&caps)); }
    OK(tempo_scheduler_init(s));
    for(unsigned repeat=0;repeat<2;repeat++) {
        if(mode==7) { OK(tempo_scheduler_run_until(s,400000));OK(tempo_scheduler_run_until(s,500000)); }
        int rc=tempo_scheduler_run(s);if(rc<0)fprintf(stderr,"mode %u: %s\n",mode,tempo_scheduler_error(s));OK(rc);
        tempo_scheduler_stats_t stats=tempo_scheduler_stats(s);
        CHECK(stats.advance_calls<256); /* no nanosecond polling */
        if(!trace_mode && !repeat)calls[mode][reverse]=stats.advance_calls;
        CHECK_U64(stats.advance_calls,calls[mode][reverse]);
        check_history(&m[receiver],expected,count,end);
        if(trace_mode==2 && (mode==2 || mode==3 || mode==8 || mode==9)) {
            unsigned linked=0;
            for(uint64_t k=0;k<tempo_trace_count(tr);k++) {
                const tempo_event_t *e=tempo_trace_at(tr,k);
                if(e->hdr.type==TEMPO_EV_PORT_WRITE && e->hdr.participant_id==ids[1]) {
                    CHECK(e->hdr.flags&TEMPO_EVF_HAS_CAUSE);bool found=false;
                    for(uint64_t j=0;j<k;j++) { const tempo_event_t *parent=tempo_trace_at(tr,j);
                        if(parent->hdr.sequence==e->cause) { CHECK_I(parent->hdr.type,TEMPO_EV_REACTION);found=true; } }
                    CHECK(found);linked++;
                }
            }
            CHECK(linked>0);
        }
        if(mode==1) { sample fan={300000,1};check_history(&m[2],&fan,1,end); }
        if(mode==10) { sample independent={500000,2};check_history(&m[3],&independent,1,end); }
        if(!repeat)OK(tempo_scheduler_reset(s));
    }
    tempo_scheduler_free(s);tempo_trace_free(tr);tempo_plan_free(plan);tempo_spec_free(spec);
}
static void matrix(void) { for(unsigned mode=0;mode<12;mode++)for(unsigned rev=0;rev<2;rev++)for(unsigned trace=0;trace<3;trace++)scenario(mode,rev,trace); }
static void repeated_same_instant(void)
{
    tempo_federation_spec_t *spec=tempo_spec_new();uint32_t a,b;OK(tempo_spec_set_quantum(spec,1000000));OK(tempo_spec_set_end_time(spec,2000000));OK(tempo_spec_set_max_microsteps(spec,4));
    OK(tempo_spec_add_participant(spec,"repeat","repair",&a));OK(tempo_spec_add_participant(spec,"receiver","repair",&b));
    OK(tempo_spec_add_port(spec,a,"out",TEMPO_PORT_OUTPUT,TEMPO_TYPE_FLOAT64,0,NULL));OK(tempo_spec_add_port(spec,b,"in",TEMPO_PORT_INPUT,TEMPO_TYPE_FLOAT64,0,NULL));OK(tempo_spec_add_connection(spec,"repeat.out","receiver.in",200000,NULL));
    tempo_plan_t *plan=tempo_compile(spec,NULL);tempo_scheduler_t *s=tempo_scheduler_new(plan);model m[2]={{.repeat=true},{0}};
    tempo_capabilities_t caps={.flags=TEMPO_CAP_EARLY_RETURN|TEMPO_CAP_SAME_TIME_ITER};for(unsigned i=0;i<2;i++)OK(tempo_scheduler_bind(s,i,&vt,&m[i],&caps));OK(tempo_scheduler_init(s));
    int rc=0;for(unsigned i=0;i<16 && !rc;i++)rc=tempo_scheduler_step(s);CHECK(rc<0);CHECK_U64(m[0].time,0);
    tempo_scheduler_free(s);tempo_plan_free(plan);tempo_spec_free(spec);
}
static int sum_changed(void *self,const uint32_t *slots,uint32_t count)
{
    model *m=self;m->ctx->outputs[0].scalar.f64=m->ctx->inputs[0].scalar.f64+m->ctx->inputs[1].scalar.f64;
    return TEMPO_OK;
}
static void multiple_input_provenance(void)
{
    for(unsigned selective=0;selective<2;selective++) {
        tempo_federation_spec_t *spec=tempo_spec_new();OK(tempo_spec_set_quantum(spec,1000000));OK(tempo_spec_set_end_time(spec,2000000));
        const char *names[]={"A","B","sum"};uint32_t ids[3];
        for(unsigned i=0;i<3;i++) { OK(tempo_spec_add_participant(spec,names[i],"repair",&ids[i]));OK(tempo_spec_add_port(spec,i,"out",TEMPO_PORT_OUTPUT,TEMPO_TYPE_FLOAT64,0,NULL)); }
        OK(tempo_spec_add_port(spec,2,"a",TEMPO_PORT_INPUT,TEMPO_TYPE_FLOAT64,0,NULL));OK(tempo_spec_add_port(spec,2,"b",TEMPO_PORT_INPUT,TEMPO_TYPE_FLOAT64,0,NULL));
        OK(tempo_spec_add_connection(spec,"A.out","sum.a",0,NULL));OK(tempo_spec_add_connection(spec,"B.out","sum.b",0,NULL));
        if(selective) { tempo_subscription_t sub=tempo_subscription_all();sub.type=TEMPO_EV_REACTION;OK(tempo_spec_subscribe(spec,&sub)); }
        tempo_plan_t *plan=tempo_compile(spec,NULL);tempo_scheduler_t *s=tempo_scheduler_new(plan);tempo_trace_t *trace=tempo_trace_new(NULL);OK(tempo_scheduler_set_trace(s,trace));
        model m[3]={ {.script={{300000,1}},.count=1}, {.script={{300000,2}},.count=1}, {0} };
        tempo_capabilities_t caps={.flags=TEMPO_CAP_EARLY_RETURN|TEMPO_CAP_SAME_TIME_ITER};
        tempo_participant_vtable_t sum=vt;sum.inputs_changed=sum_changed;
        for(unsigned i=0;i<3;i++)OK(tempo_scheduler_bind(s,i,i==2?&sum:&vt,&m[i],&caps));
        OK(tempo_scheduler_init(s));OK(tempo_scheduler_run(s));
        CHECK_F(m[2].ctx->outputs[0].scalar.f64,3,0);unsigned reactions=0,members=0;uint64_t batch=TEMPO_SEQUENCE_NONE;
        for(uint64_t i=0;i<tempo_trace_count(trace);i++) {
            const tempo_event_t *e=tempo_trace_at(trace,i);
            if(e->hdr.type==TEMPO_EV_INPUT_BATCH)batch=e->hdr.sequence;
            if(e->hdr.type==TEMPO_EV_BATCH_MEMBER) { CHECK_U64(e->arg1,batch);CHECK(e->hdr.flags&TEMPO_EVF_HAS_CAUSE);members++; }
            if(e->hdr.type==TEMPO_EV_REACTION) {
                CHECK_U64(e->arg0,2);reactions++;
                if(selective)CHECK(!(e->hdr.flags&TEMPO_EVF_HAS_CAUSE));
                else { CHECK(e->hdr.flags&TEMPO_EVF_HAS_CAUSE);CHECK_U64(e->cause,batch); }
            }
        }
        CHECK_U64(reactions,1);CHECK_U64(members,selective?0:2);
        tempo_scheduler_free(s);tempo_trace_free(trace);tempo_plan_free(plan);tempo_spec_free(spec);
    }
}
static void invalid_subscriptions(void)
{
    for(unsigned i=0;i<3;i++) {
        tempo_federation_spec_t *spec=tempo_spec_new();uint32_t id;OK(tempo_spec_set_end_time(spec,100));OK(tempo_spec_add_participant(spec,"test","repair",&id));
        tempo_subscription_t sub=tempo_subscription_all();
        if(i==0)sub.type=65536;
        if(i==1){sub.arg_mask=1;sub.arg_value=2;}
        if(i==2)sub.flags=8;
        OK(tempo_spec_subscribe(spec,&sub));tempo_diagnostics_t d;tempo_plan_t *plan=tempo_compile(spec,&d);CHECK(!plan);CHECK(strstr(d.location,"subscriptions"));
        tempo_plan_free(plan);tempo_spec_free(spec);
    }
}
int main(void) { RUN(matrix);RUN(repeated_same_instant);RUN(multiple_input_provenance);RUN(invalid_subscriptions);return TEST_RESULT(); }
