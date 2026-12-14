#include "tempo/tempo.h"
#include "tempo_test.h"
#define OK(x) CHECK_I((x),TEMPO_OK)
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
    m->time=g->allowed.time; return TEMPO_OK;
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
/* Test authority bridge. Same leaf descriptor above runs directly or inside a
 * worker. Real socket/session machinery is separate from this bridge. */
typedef struct proxy { tempo_worker_t *worker; const tempo_adapter_context_t *ctx; uint64_t sequence; } proxy;
static int publish(proxy *p)
{
    uint32_t count=(uint32_t)tempo_worker_effect_count(p->worker);
    const tempo_worker_effect_t **effects=count?malloc(count*sizeof(*effects)):NULL;
    if (count && !effects) return TEMPO_ERR_NO_MEMORY;
    for (uint32_t i=0;i<count;i++) effects[i]=tempo_worker_effect(p->worker,i);
    p->sequence++;
    tempo_wire_message_t envelope={TEMPO_V2_INIT(tempo_wire_message_t),.type=TEMPO_WIRE_OUTPUT_BATCH,
        .source=p->ctx->participant_id+1,.origin=p->ctx->participant_id+1,.destination=0,
        .epoch=1,.sequence=p->sequence,.request_id=p->sequence};
    tempo_wire_frame_t *frame=NULL;
    int rc=tempo_wire_pack_effects(&envelope,effects,count,4096,&frame); free(effects);
    if (rc<0) return rc;
    tempo_wire_effects_t *batch=NULL; rc=tempo_wire_unpack_effects(frame,128,&batch);
    for (uint32_t i=0;rc==TEMPO_OK && i<tempo_wire_effects_count(batch);i++) {
        tempo_worker_effect_t e; rc=tempo_wire_effect_at(batch,i,&e); if (rc<0) break;
        rc=e.kind==TEMPO_WORKER_EMIT?tempo_emit(p->ctx,e.port,e.production,&e.value):
            tempo_schedule_at(p->ctx,e.port,e.production,e.receive,&e.value);
    }
    tempo_wire_effects_free(batch); tempo_wire_frame_free(frame);
    return rc<0?rc:tempo_worker_acknowledge(p->worker);
}
static int proxy_init(void *self,const tempo_adapter_context_t *ctx,tempo_capabilities_v2_t *actual)
{ proxy *p=self; p->ctx=ctx; int rc=tempo_worker_start(p->worker); if (rc<0) return rc; rc=tempo_worker_capabilities(p->worker,actual); return rc<0?rc:publish(p); }
static int proxy_advance(void *self,const tempo_time_grant_t *g,tempo_step_result_t *out)
{ proxy *p=self; int rc=tempo_worker_advance(p->worker,g,out); return rc<0?rc:publish(p); }
static int proxy_event(void *self,const tempo_message_t *e)
{ proxy *p=self; int rc=tempo_worker_event(p->worker,e); return rc<0?rc:publish(p); }
static int proxy_bound(void *self,tempo_bound_t *out) { return tempo_worker_output_bound(((proxy *)self)->worker,out); }
static void proxy_destroy(void *self) { tempo_worker_free(((proxy *)self)->worker); }
static tempo_plan_t *plan(tempo_time_t delay,bool reverse,uint32_t *src,uint32_t *dst)
{
    tempo_federation_spec_t *s=tempo_spec_new(); OK(tempo_spec_set_end_time(s,2000000));
    if (reverse) { OK(tempo_spec_add_participant(s,"destination","fixture",dst)); OK(tempo_spec_add_participant(s,"source","fixture",src)); }
    else { OK(tempo_spec_add_participant(s,"source","fixture",src)); OK(tempo_spec_add_participant(s,"destination","fixture",dst)); }
    OK(tempo_spec_add_port(s,*src,"out",TEMPO_PORT_OUTPUT,TEMPO_TYPE_FLOAT64,0,NULL));
    OK(tempo_spec_add_port(s,*dst,"in",TEMPO_PORT_INPUT,TEMPO_TYPE_FLOAT64,0,NULL));
    tempo_connection_config_t c={TEMPO_V2_INIT(tempo_connection_config_t),.kind=TEMPO_COMM_EVENT,.delay=delay};
    OK(tempo_spec_connect(s,"source.out","destination.in",&c,NULL));
    tempo_plan_t *p=tempo_compile(s,NULL); CHECK(p); tempo_spec_free(s); return p;
}
static tempo_worker_t *worker(tempo_plan_t *p,uint32_t id,model *m)
{
    tempo_worker_config_t c={TEMPO_V2_INIT(tempo_worker_config_t),.participant=id,.max_effects=16,.max_payload=4096,.max_effect_bytes=4096};
    tempo_worker_t *w=tempo_worker_new(p,&c,&adapter,m); CHECK(w); return w;
}
static void causality(void)
{
    tempo_time_t delays[]={0,200000,1000000};
    for (unsigned d=0;d<3;d++) for (unsigned reverse=0;reverse<2;reverse++) for (unsigned remote=0;remote<2;remote++) {
        uint32_t src,dst; tempo_plan_t *p=plan(delays[d],reverse,&src,&dst);
        model source={.source=1},destination={0}; proxy a={0},b={0};
        tempo_runtime_config_t cfg={TEMPO_V2_INIT(tempo_runtime_config_t),.end=2000000,.work_budget=2,.max_microsteps=32,.max_payload=4096,.max_pending=128};
        tempo_runtime_t *r=tempo_runtime_new(p,&cfg); CHECK(r);
        tempo_adapter_t bridge=adapter;
        bridge.initialize=proxy_init; bridge.advance=proxy_advance; bridge.event=proxy_event; bridge.output_bound=proxy_bound; bridge.destroy=proxy_destroy;
        if (remote) {
            a.worker=worker(p,src,&source); b.worker=worker(p,dst,&destination);
            OK(tempo_runtime_bind(r,src,&bridge,&a)); OK(tempo_runtime_bind(r,dst,&bridge,&b));
        } else { OK(tempo_runtime_bind(r,src,&adapter,&source)); OK(tempo_runtime_bind(r,dst,&adapter,&destination)); }
        tempo_conservative_config_t policy={TEMPO_V2_INIT(tempo_conservative_config_t),.window=1000000,.stall_limit=8};
        OK(tempo_runtime_start(r,tempo_conservative_policy(),&policy));
        int rc=tempo_runtime_run(r); if (rc<0) fprintf(stderr,"%s\n",tempo_runtime_error(r));
        CHECK_I(rc,TEMPO_COMPLETE); CHECK_U64(destination.delivered,300000+delays[d]); CHECK_U64(destination.reactions,1);
        CHECK_F(destination.integral,1700000-delays[d],0.1); CHECK_U64(tempo_runtime_committed_count(r),1);
        const tempo_message_t *e=tempo_runtime_committed_event(r,0);
        CHECK(e); if(e) { CHECK_U64(e->production.time,300000); CHECK_U64(e->receive.time,300000+delays[d]); CHECK_U64(e->receive.microstep,delays[d]?0:1); }
        tempo_runtime_free(r); CHECK_U64(source.destroyed,1); CHECK_U64(destination.destroyed,1); tempo_plan_free(p);
    }
}
static void operation_failures(void)
{
    for (unsigned mode=0;mode<4;mode++) {
        uint32_t src,dst; tempo_plan_t *p=plan(0,false,&src,&dst); model m={.source=1,.overshoot=mode==0,.ignore_failure=mode==1};
        tempo_worker_t *w=worker(p,src,&m); OK(tempo_worker_start(w));
        tempo_time_grant_t g={.request_id=42,.allowed={1000000,0},.phase=TEMPO_CLOSED_BOUNDARY}; tempo_step_result_t out;
        CHECK_I(tempo_worker_advance(w,&g,&out),TEMPO_WAITING); OK(tempo_worker_acknowledge(w));
        if (mode==2) g.provisional=1;
        if (mode==3) g.allowed.time=3000000;
        CHECK(tempo_worker_advance(w,&g,&out)<0); CHECK_U64(tempo_worker_effect_count(w),0);
        CHECK(strstr(tempo_worker_error(w),"worker participant 'source'"));
        tempo_worker_free(w); CHECK_U64(m.destroyed,1); tempo_plan_free(p);
    }
}
typedef struct bytes_model { const tempo_adapter_context_t *ctx; unsigned count,destroyed; } bytes_model;
static int bytes_init(void *self,const tempo_adapter_context_t *ctx,tempo_capabilities_v2_t *actual)
{
    bytes_model *m=self; m->ctx=ctx;
    uint8_t data[]={0,255,3}; tempo_payload_t v={.type=TEMPO_TYPE_BYTES,.bytes=data,.size=sizeof(data)};
    int rc=tempo_schedule(ctx,0,ctx->start,&v); memset(data,9,sizeof(data)); return rc;
}
static int bytes_event(void *self,const tempo_message_t *e)
{
    bytes_model *m=self; m->count++;
    if (m->ctx->inputs[0].len!=3 || m->ctx->inputs[0].bytes[1]!=255) return TEMPO_ERR_PARTICIPANT;
    return tempo_emit(m->ctx,0,e->receive,&e->value);
}
static void bytes_destroy(void *self) { ((bytes_model *)self)->destroyed++; }
static void owned_effects(void)
{
    tempo_federation_spec_t *s=tempo_spec_new(); uint32_t id;
    OK(tempo_spec_set_end_time(s,100)); OK(tempo_spec_add_participant(s,"bytes","fixture",&id));
    OK(tempo_spec_add_port(s,id,"in",TEMPO_PORT_INPUT,TEMPO_TYPE_BYTES,3,NULL));
    OK(tempo_spec_add_port(s,id,"out",TEMPO_PORT_OUTPUT,TEMPO_TYPE_BYTES,3,NULL));
    tempo_plan_t *p=tempo_compile(s,NULL); CHECK(p); tempo_spec_free(s);
    tempo_adapter_t a={TEMPO_V2_INIT(tempo_adapter_t),.name="bytes",
        .capabilities={TEMPO_V2_INIT(tempo_capabilities_v2_t),.resolution=1,
            .features=TEMPO_FEATURE_EVENT|TEMPO_FEATURE_REGISTERED_WORK|TEMPO_FEATURE_RESTORE_COMPLETE},
        .initialize=bytes_init,.event=bytes_event,.destroy=bytes_destroy};
    /* Complete restoration is deliberately not exposed by this worker profile. */
    for (unsigned limit=2;limit<=3;limit++) {
        bytes_model m={0}; tempo_worker_config_t c={TEMPO_V2_INIT(tempo_worker_config_t),.participant=id,
            .max_effects=2,.max_payload=limit,.max_effect_bytes=4096};
        tempo_worker_t *w=tempo_worker_new(p,&c,&a,&m); CHECK(w);
        if (limit==2) { CHECK_I(tempo_worker_start(w),TEMPO_ERR_OVERFLOW); CHECK_U64(tempo_worker_effect_count(w),0); }
        else {
            OK(tempo_worker_start(w)); tempo_capabilities_v2_t caps; OK(tempo_worker_capabilities(w,&caps));
            CHECK(!(caps.features&TEMPO_FEATURE_RESTORE_COMPLETE)); CHECK_U64(tempo_worker_effect_count(w),1);
            const tempo_worker_effect_t *timer=tempo_worker_effect(w,0); CHECK(timer);
            if (timer) { CHECK_I(timer->kind,TEMPO_WORKER_TIMER); CHECK_U64(timer->receive.time,0); CHECK_U64(timer->value.bytes[1],255); }
            OK(tempo_worker_acknowledge(w));
            uint8_t data[]={0,255,3};
            tempo_message_t event={.instance=1,.epoch=1,.destination=id,.destination_port=0,
                .value={.type=TEMPO_TYPE_BYTES,.bytes=data,.size=3},.order={.source=0,.destination=id,.emission=1}};
            OK(tempo_worker_event(w,&event)); CHECK_U64(m.count,1);
            CHECK_I(tempo_worker_event(w,&event),TEMPO_WAITING);
            memset(data,8,sizeof(data));
            const tempo_worker_effect_t *output=tempo_worker_effect(w,0); CHECK(output);
            if (output) { CHECK_I(output->kind,TEMPO_WORKER_EMIT); CHECK_U64(output->value.bytes[1],255); }
            OK(tempo_worker_acknowledge(w)); data[0]=0; data[1]=255; data[2]=3;
            event.instance=2; event.order.emission=2;
            OK(tempo_worker_event(w,&event)); CHECK_U64(m.count,2); /* equal bytes are another occurrence */
            OK(tempo_worker_acknowledge(w));
            CHECK(tempo_worker_event(w,&event)<0); CHECK_U64(m.count,2); /* unordered replay fails */
        }
        tempo_worker_free(w); CHECK_U64(m.destroyed,1);
    }
    tempo_plan_free(p);
}
int main(void) { RUN(causality); RUN(operation_failures); RUN(owned_effects); return TEST_RESULT(); }
