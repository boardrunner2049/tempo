#include "tempo/tempo.h"
#include "tempo_test.h"
#include <math.h>

typedef struct { tempo_time_t time; double x,u; bool announced,fired; unsigned received,fires; tempo_tag_t last; } state;
typedef struct {
    const tempo_adapter_context_t *ctx;
    state s;
    double initial;
    tempo_time_t trigger,max_reached;
    bool source,registered,echo,ignore_boundary,mutate_boundary,coupled,history_variant;
    bool unresolved,overshoot,no_boundary_cap;
    unsigned advances,probes,saves,releases;
} model;
static void output(model *m) { m->ctx->outputs[0].scalar.f64=m->source ? m->s.u : m->s.x; }
static int announce(model *m, tempo_tag_t production)
{
    tempo_tag_t receive;
    int rc=tempo_tag_after(production,0,&receive); if (rc<0) return rc;
    tempo_payload_t one={.type=TEMPO_TYPE_INT64,.scalar.i64=1};
    rc=tempo_schedule_at(m->ctx,0,production,receive,&one);
    if (rc==TEMPO_OK) m->s.announced=true;
    return rc;
}
static int initialize(void *self,const tempo_adapter_context_t *ctx,tempo_capabilities_v2_t *actual)
{
    model *m=self; m->ctx=ctx; m->s=(state){.time=ctx->start.time,.x=m->initial}; output(m);
    if (m->registered && m->trigger!=TEMPO_TIME_NEVER) {
        tempo_payload_t one={.type=TEMPO_TYPE_INT64,.scalar.i64=1};
        m->s.announced=true;
        return tempo_schedule(ctx,0,tempo_tag(m->trigger,0),&one);
    }
    return TEMPO_OK;
}
static int boundary(void *self,tempo_tag_t tag)
{
    model *m=self; m->probes++;
    if (m->mutate_boundary) { m->ctx->outputs[0].scalar.f64++; return TEMPO_OK; }
    if (!m->ignore_boundary && m->source && !m->s.fired && !m->s.announced && m->s.time==m->trigger)
        return announce(m,tag);
    return TEMPO_OK;
}
static int advance(void *self,const tempo_time_grant_t *grant,tempo_step_result_t *result)
{
    model *m=self; m->advances++;
    CHECK(grant->allowed.time>m->s.time); CHECK(grant->provisional);
    tempo_time_t target=grant->allowed.time;
    bool found=m->source && !m->s.fired && !m->s.announced && m->trigger>=m->s.time && m->trigger<=target;
    if (found) target=m->trigger;
    if (m->unresolved) target=m->s.time+(target-m->s.time)/2;
    if (m->overshoot) target++;
    if (!m->source) m->s.x+=(double)(target-m->s.time)*1e-9*(m->coupled ? m->ctx->inputs[2].scalar.f64 : m->s.u);
    m->s.time=target; if (target>m->max_reached) m->max_reached=target; output(m);
    *result=(tempo_step_result_t){.request_id=grant->request_id,.reached=tempo_tag(target,0),
        .phase=TEMPO_PRE_EVENT,.reason=found||m->unresolved?TEMPO_EVENT:TEMPO_TARGET_REACHED};
    if (m->unresolved) return TEMPO_OK;
    if (found) return announce(m,tempo_tag(target,0));
    if (m->history_variant) {
        tempo_payload_t v={.type=TEMPO_TYPE_FLOAT64,.scalar.f64=m->s.x};
        return tempo_schedule_at(m->ctx,1,tempo_tag(target,0),tempo_tag(2000000000,0),&v);
    }
    return TEMPO_OK;
}
static int event(void *self,const tempo_message_t *message)
{
    model *m=self;
    if (!m->registered) CHECK_U64(m->s.time,message->receive.time);
    m->s.time=message->receive.time;
    if (message->destination_port==0) {
        m->s.fired=true; m->s.announced=false; m->s.fires++; m->s.u=1; output(m);
        tempo_payload_t one={.type=TEMPO_TYPE_FLOAT64,.scalar.f64=1};
        return tempo_emit(m->ctx,0,message->receive,&one);
    }
    m->s.u=message->value.scalar.f64; m->s.received++; m->s.last=message->receive; output(m);
    if (m->echo) return tempo_emit(m->ctx,0,message->receive,&message->value);
    return TEMPO_OK;
}
static int save(void *self,void **token,size_t *bytes)
{
    model *m=self; state *s=malloc(sizeof(*s)); if (!s) return TEMPO_ERR_NO_MEMORY;
    *s=m->s; *token=s; *bytes=sizeof(*s); m->saves++; return TEMPO_OK;
}
static int restore(void *self,const void *token) { ((model *)self)->s=*(const state *)token; return TEMPO_OK; }
static void release(void *self,void *token) { ((model *)self)->releases++; free(token); }
static int reset(void *self) { model *m=self; return initialize(m,m->ctx,NULL); }
static const tempo_adapter_t adapter={TEMPO_V2_INIT(tempo_adapter_t),.name="hybrid-fixture",
    .capabilities={TEMPO_V2_INIT(tempo_capabilities_v2_t),.resolution=1,
        .features=TEMPO_FEATURE_VARIABLE_STEP|TEMPO_FEATURE_PRE_EVENT|TEMPO_FEATURE_EARLY_RETURN|
            TEMPO_FEATURE_EVENT|TEMPO_FEATURE_BOUNDARY_EVENTS|TEMPO_FEATURE_CONSTANT_INPUT|
            TEMPO_FEATURE_RESTORE_COMPLETE|TEMPO_FEATURE_STAGED_EFFECTS|TEMPO_FEATURE_RESET},
    .initialize=initialize,.advance=advance,.boundary=boundary,.event=event,.save_state=save,
    .restore_state=restore,.release_state=release,.reset=reset};
typedef struct { tempo_plan_t *plan; tempo_runtime_t *runtime; uint32_t source,sink; } fixture;
static fixture setup(model *a,model *b,bool reverse,tempo_time_t delay,tempo_time_t end,bool sampled)
{
    fixture f={0}; tempo_federation_spec_t *s=tempo_spec_new();
    tempo_spec_set_policy(s,"hybrid"); tempo_spec_set_end_time(s,end);
    CHECK_I(tempo_spec_add_participant(s,reverse?"sink":"source","fixture",reverse?&f.sink:&f.source),TEMPO_OK);
    CHECK_I(tempo_spec_add_participant(s,reverse?"source":"sink","fixture",reverse?&f.source:&f.sink),TEMPO_OK);
    for (uint32_t i=0;i<2;i++) {
        CHECK_I(tempo_spec_add_port(s,i,"timer",TEMPO_PORT_INPUT,TEMPO_TYPE_INT64,0,NULL),TEMPO_OK);
        CHECK_I(tempo_spec_add_port(s,i,"command",TEMPO_PORT_INPUT,TEMPO_TYPE_FLOAT64,0,NULL),TEMPO_OK);
        CHECK_I(tempo_spec_add_port(s,i,"sample",TEMPO_PORT_INPUT,TEMPO_TYPE_FLOAT64,0,NULL),TEMPO_OK);
        CHECK_I(tempo_spec_add_port(s,i,"out",TEMPO_PORT_OUTPUT,TEMPO_TYPE_FLOAT64,0,NULL),TEMPO_OK);
    }
    tempo_connection_config_t connection={TEMPO_V2_INIT(tempo_connection_config_t),.kind=TEMPO_COMM_EVENT,.delay=delay};
    CHECK_I(tempo_spec_connect(s,"source.out","sink.command",&connection,NULL),TEMPO_OK);
    connection.delay=0; CHECK_I(tempo_spec_connect(s,"sink.out","source.command",&connection,NULL),TEMPO_OK);
    if (sampled) {
        connection.kind=TEMPO_COMM_SAMPLED; connection.sampling=TEMPO_SAMPLE_CONSTANT;
        CHECK_I(tempo_spec_connect(s,"source.out","sink.sample",&connection,NULL),TEMPO_OK);
        CHECK_I(tempo_spec_connect(s,"sink.out","source.sample",&connection,NULL),TEMPO_OK);
    }
    tempo_diagnostics_t diagnostic; f.plan=tempo_compile(s,&diagnostic); CHECK(f.plan); tempo_spec_free(s);
    tempo_runtime_config_t config={TEMPO_V2_INIT(tempo_runtime_config_t),.end=end,.work_budget=1,
        .max_microsteps=32,.max_pending=128,.max_payload=1024,.diagnostic_capacity=1000};
    f.runtime=tempo_runtime_new(f.plan,&config); CHECK(f.runtime);
    tempo_adapter_t source_adapter=adapter;
    if (a->no_boundary_cap) source_adapter.capabilities.features &= ~TEMPO_FEATURE_BOUNDARY_EVENTS;
    if (a->registered) {
        source_adapter.advance=NULL; source_adapter.boundary=NULL;
        source_adapter.capabilities.features &= ~(TEMPO_FEATURE_VARIABLE_STEP|TEMPO_FEATURE_PRE_EVENT|TEMPO_FEATURE_EARLY_RETURN|TEMPO_FEATURE_BOUNDARY_EVENTS|TEMPO_FEATURE_CONSTANT_INPUT);
        source_adapter.capabilities.features |= TEMPO_FEATURE_REGISTERED_WORK;
    }
    CHECK_I(tempo_runtime_bind(f.runtime,f.source,&source_adapter,a),TEMPO_OK);
    CHECK_I(tempo_runtime_bind(f.runtime,f.sink,&adapter,b),TEMPO_OK);
    return f;
}
static tempo_hybrid_config_t configuration(tempo_time_t step,uint32_t order[2],bool adaptive,bool iterative)
{
    tempo_hybrid_config_t c={TEMPO_V2_INIT(tempo_hybrid_config_t),.max_boundary_retries=16,
        .numerical={TEMPO_V2_INIT(tempo_numerical_config_t),.step=step,.order=order,.order_count=2,
            .iterative=iterative,.max_iterations=100,.absolute_tolerance=1e-10,.relative_tolerance=1e-10,
            .step_control=adaptive?TEMPO_STEP_DOUBLING:TEMPO_STEP_FIXED,
            .min_step=2,.max_step=step,.max_retries=10,.error_absolute_tolerance=.001}};
    return c;
}
static int run(fixture *f)
{
    int rc=tempo_runtime_run(f->runtime);
    if (rc<0) fprintf(stderr,"hybrid error: %s\n",tempo_runtime_error(f->runtime));
    return rc;
}
static void cleanup(fixture *f,model *a,model *b)
{
    tempo_runtime_free(f->runtime); tempo_plan_free(f->plan);
    CHECK_U64(a->saves,a->releases); CHECK_U64(b->saves,b->releases);
}
static void exact_input_and_same_time_mode(void)
{
    for (unsigned adaptive=0;adaptive<2;adaptive++) for (unsigned iterative=0;iterative<2;iterative++) {
        model a={.source=true,.trigger=TEMPO_TIME_NEVER},b={.trigger=TEMPO_TIME_NEVER,.echo=true};
        fixture f=setup(&a,&b,true,0,1000000000,false); uint32_t order[]={0,1};
        tempo_hybrid_config_t c=configuration(1000000000,order,adaptive,iterative);
        tempo_payload_t value={.type=TEMPO_TYPE_FLOAT64,.scalar.f64=1};
        CHECK_I(tempo_runtime_inject(f.runtime,f.sink,1,tempo_tag(300000000,0),&value),TEMPO_OK);
        CHECK_I(tempo_runtime_inject(f.runtime,f.sink,1,tempo_tag(1000000000,0),&value),TEMPO_OK);
        CHECK_I(tempo_runtime_start(f.runtime,tempo_hybrid_policy(),&c),TEMPO_OK);
        for (unsigned repeat=0;repeat<2;repeat++) {
            CHECK_I(run(&f),TEMPO_COMPLETE); CHECK_F(b.s.x,.7,1e-12);
            CHECK_U64(b.s.received,1); CHECK_U64(b.s.last.time,300000000); CHECK_U64(b.s.last.microstep,0);
            CHECK_U64(a.s.received,1); CHECK_U64(a.s.last.time,300000000); CHECK_U64(a.s.last.microstep,1);
            CHECK_U64(b.s.time,1000000000); CHECK_U64(tempo_runtime_statistics(f.runtime).events,2);
            CHECK(tempo_runtime_peek(f.runtime)); CHECK_U64(tempo_runtime_statistics(f.runtime).state_bytes,0);
            if (!repeat) CHECK_I(tempo_runtime_reset(f.runtime),TEMPO_OK);
        }
        cleanup(&f,&a,&b);
    }
}
static void hidden_early_boundary(void)
{
    const tempo_time_t delays[]={0,200000,1000000};
    for (unsigned delay=0;delay<3;delay++) for (unsigned reverse=0;reverse<2;reverse++)
    for (unsigned adaptive=0;adaptive<2;adaptive++) {
        model a={.source=true,.trigger=300000},b={.trigger=TEMPO_TIME_NEVER};
        fixture f=setup(&a,&b,reverse,delays[delay],2000000,false); uint32_t order[]={0,1};
        tempo_hybrid_config_t c=configuration(1000000,order,adaptive,false);
        CHECK_I(tempo_runtime_start(f.runtime,tempo_hybrid_policy(),&c),TEMPO_OK);
        CHECK_I(run(&f),TEMPO_COMPLETE);
        CHECK_F(b.s.x*1e9,(double)(2000000-300000-delays[delay]),.01);
        CHECK_U64(b.s.received,1); CHECK_U64(b.s.last.time,300000+delays[delay]);
        CHECK_U64(a.s.fires,1); CHECK_U64(tempo_runtime_statistics(f.runtime).events,2);
        CHECK(tempo_runtime_statistics(f.runtime).restores>=2);
        CHECK_U64(tempo_runtime_statistics(f.runtime).state_bytes,0);
        bool early=false, larger_grant=false;
        size_t count; const tempo_observation_t *observations=tempo_runtime_observations(f.runtime,&count);
        for (size_t i=0;i<count;i++) if (observations[i].kind==TEMPO_OBS_REACHED &&
            observations[i].participant==f.source && observations[i].tag.time==300000) early=true;
        CHECK(early);
        for (size_t i=0;i<count;i++) if (observations[i].kind==TEMPO_OBS_GRANT &&
            observations[i].participant==f.source && observations[i].tag.time>300000) {
            for (size_t j=i+1;j<count;j++) if (observations[j].kind==TEMPO_OBS_REACHED &&
                observations[j].participant==f.source && observations[j].trial==observations[i].trial &&
                observations[j].tag.time==300000) larger_grant=true;
        }
        CHECK(larger_grant);
        for (size_t i=0;i<tempo_runtime_committed_count(f.runtime);i++) CHECK(!(tempo_runtime_committed_event(f.runtime,i)->flags&TEMPO_MESSAGE_PROVISIONAL));
        cleanup(&f,&a,&b);
    }
}
static void registered_source_and_zero_boundary(void)
{
    for (unsigned registered=0;registered<2;registered++) for (unsigned zero=0;zero<2;zero++) {
        model a={.source=true,.trigger=zero?0:300000000,.registered=registered},b={.trigger=TEMPO_TIME_NEVER};
        fixture f=setup(&a,&b,true,0,1000000000,false); uint32_t order[]={0,1};
        tempo_hybrid_config_t c=configuration(1000000000,order,false,false);
        CHECK_I(tempo_runtime_start(f.runtime,tempo_hybrid_policy(),&c),TEMPO_OK);
        CHECK_I(run(&f),TEMPO_COMPLETE); CHECK_F(b.s.x,zero?1:.7,1e-12);
        CHECK_U64(a.s.fires,1); CHECK_U64(b.s.received,1); CHECK_U64(b.s.last.time,zero?0:300000000);
        cleanup(&f,&a,&b);
    }
}
static void history_and_contract_failures(void)
{
    for (unsigned mode=0;mode<4;mode++) {
        model a={.source=mode<2,.trigger=mode==0?0:TEMPO_TIME_NEVER,
            .ignore_boundary=mode==0,.mutate_boundary=mode==1,.initial=mode>=2?1:0,
            .coupled=mode==3,.history_variant=mode>=2};
        model b={.trigger=TEMPO_TIME_NEVER,.initial=mode>=2?2:0,.coupled=mode==3};
        fixture f=setup(&a,&b,true,0,500000000,mode==3); uint32_t order[]={0,1};
        tempo_hybrid_config_t c=configuration(500000000,order,mode==2,mode==3);
        CHECK_I(tempo_runtime_start(f.runtime,tempo_hybrid_policy(),&c),TEMPO_OK);
        int rc=tempo_runtime_run(f.runtime); CHECK(rc<0);
        const char *message=tempo_runtime_error(f.runtime);
        CHECK(strstr(message,mode==0?"not rediscovered":mode==1?"changed outputs":mode==2?"different exact-event histories":"changed exact-event history"));
        CHECK_U64(tempo_runtime_statistics(f.runtime).events,0); CHECK(tempo_runtime_peek(f.runtime)==NULL);
        if (mode!=1) { CHECK_U64(a.s.time,0); CHECK_U64(b.s.time,0); }
        CHECK_U64(tempo_runtime_statistics(f.runtime).state_bytes,0);
        cleanup(&f,&a,&b);
    }
}
static void progress_and_capability_errors(void)
{
    for (unsigned mode=0;mode<3;mode++) {
        model a={.source=true,.trigger=TEMPO_TIME_NEVER,.unresolved=mode==0,.overshoot=mode==1,.no_boundary_cap=mode==2};
        model b={.trigger=TEMPO_TIME_NEVER};
        fixture f=setup(&a,&b,true,0,1000000000,false); uint32_t order[]={0,1};
        tempo_hybrid_config_t c=configuration(1000000000,order,false,false); c.max_boundary_retries=3;
        int rc=tempo_runtime_start(f.runtime,tempo_hybrid_policy(),&c);
        if (mode==2) { CHECK_I(rc,TEMPO_ERR_UNSUPPORTED); CHECK(strstr(tempo_runtime_error(f.runtime),"BOUNDARY_EVENTS")); CHECK_U64(a.advances,0); }
        else {
            CHECK_I(rc,TEMPO_OK); CHECK(tempo_runtime_run(f.runtime)<0);
            CHECK(strstr(tempo_runtime_error(f.runtime),mode==0?"localization failed":"malformed numerical"));
            CHECK_U64(a.s.time,0); CHECK_U64(b.s.time,0);
            CHECK_U64(tempo_runtime_statistics(f.runtime).accepted_steps,0);
            CHECK(a.advances<=4);
        }
        CHECK_U64(tempo_runtime_statistics(f.runtime).state_bytes,0);
        cleanup(&f,&a,&b);
    }
}
static void delegated_boundaries(void)
{
    for (unsigned registered=0;registered<2;registered++) {
        model a={.source=true,.trigger=300000000,.registered=registered};
        model b={.trigger=TEMPO_TIME_NEVER,.echo=true};
        fixture f=setup(&a,&b,true,0,1000000000,false); uint32_t order[]={0,1};
        tempo_hybrid_config_t c=configuration(1000000000,order,false,false);
        tempo_payload_t at_end={.type=TEMPO_TYPE_FLOAT64,.scalar.f64=2};
        CHECK_I(tempo_runtime_inject(f.runtime,f.sink,1,tempo_tag(1000000000,0),&at_end),TEMPO_OK);
        CHECK_I(tempo_runtime_start(f.runtime,tempo_hybrid_policy(),&c),TEMPO_OK);
        CHECK_I(tempo_runtime_delegate_events(f.runtime),TEMPO_OK);
        for (unsigned repeat=0;repeat<2;repeat++) {
            CHECK(tempo_runtime_events_delegated(f.runtime));
            CHECK_I(run(&f),TEMPO_WAITING);
            CHECK_U64(a.s.fires,0); CHECK_U64(b.s.received,0); CHECK_F(b.s.x,0,0);
            for (uint32_t i=0;i<2;i++) {
                tempo_progress_state_t clocks; CHECK_I(tempo_runtime_clocks(f.runtime,i,&clocks),TEMPO_OK);
                CHECK_U64(clocks.reached.reached.time,300000000);
            }
            const tempo_message_t *pending=tempo_runtime_peek(f.runtime); CHECK(pending);
            tempo_tag_t tag=pending->receive; uint64_t instance=pending->instance;
            CHECK_U64(tag.time,300000000); CHECK_U64(tag.microstep,registered?0:1);
            CHECK_I(tempo_runtime_dispatch(f.runtime),TEMPO_WAITING);
            CHECK_I(tempo_runtime_dispatch_boundary(f.runtime,tempo_tag(tag.time,tag.microstep+1)),TEMPO_ERR_INVALID_ARG);
            CHECK_U64(tempo_runtime_peek(f.runtime)->instance,instance);
            CHECK_I(tempo_runtime_set_limit(f.runtime,tag.time),TEMPO_OK);
            CHECK_I(tempo_runtime_dispatch_boundary(f.runtime,tag),TEMPO_PROGRESSED);
            CHECK_U64(a.s.fires,1); CHECK_U64(tempo_runtime_limit(f.runtime),tag.time);
            pending=tempo_runtime_peek(f.runtime); CHECK(pending); tag=pending->receive;
            CHECK_I(tempo_runtime_dispatch_boundary(f.runtime,tag),TEMPO_WAITING);
            for (unsigned reaction=0;reaction<2;reaction++) {
                for (uint32_t i=0;i<2;i++) CHECK_I(tempo_runtime_probe_boundary(f.runtime,i),TEMPO_OK);
                pending=tempo_runtime_peek(f.runtime); CHECK(pending); tag=pending->receive;
                CHECK_U64(tag.time,300000000); CHECK_U64(tag.microstep,(registered?1:2)+reaction);
                CHECK_I(tempo_runtime_dispatch_boundary(f.runtime,tag),TEMPO_PROGRESSED);
                CHECK_U64(tempo_runtime_limit(f.runtime),300000000);
            }
            CHECK_U64(b.s.received,1); CHECK_U64(a.s.received,1); CHECK_U64(tempo_runtime_committed_count(f.runtime),3);
            CHECK_I(tempo_runtime_set_limit(f.runtime,1000000000),TEMPO_OK);
            CHECK_I(run(&f),TEMPO_COMPLETE); CHECK_F(b.s.x,.7,1e-12);
            CHECK(tempo_runtime_peek(f.runtime)); CHECK_U64(tempo_runtime_peek(f.runtime)->receive.time,1000000000);
            CHECK_I(tempo_runtime_dispatch_boundary(f.runtime,tempo_tag(1000000000,0)),TEMPO_ERR_INVALID_ARG);
            CHECK_U64(b.s.received,1);
            CHECK_U64(b.s.time,1000000000); CHECK_U64(a.saves,a.releases); CHECK_U64(b.saves,b.releases);
            if (!repeat) CHECK_I(tempo_runtime_reset(f.runtime),TEMPO_OK);
        }
        cleanup(&f,&a,&b);
    }
}
static void delegated_scope_replay(void)
{
    model a={.source=true,.trigger=300000000},b={.trigger=TEMPO_TIME_NEVER};
    fixture f=setup(&a,&b,false,0,1000000000,false); uint32_t order[]={0,1};
    tempo_hybrid_config_t c=configuration(1000000000,order,false,false);
    CHECK_I(tempo_runtime_start(f.runtime,tempo_hybrid_policy(),&c),TEMPO_OK);
    CHECK_I(tempo_runtime_delegate_events(f.runtime),TEMPO_OK); CHECK_I(run(&f),TEMPO_WAITING);
    tempo_tag_t tag=tempo_runtime_peek(f.runtime)->receive; uint64_t original=tempo_runtime_peek(f.runtime)->instance;
    tempo_scope_t *scope; CHECK_I(tempo_scope_begin(f.runtime,&scope),TEMPO_OK);
    CHECK_I(tempo_runtime_dispatch_boundary(f.runtime,tag),TEMPO_PROGRESSED);
    uint64_t invalidated=tempo_runtime_peek(f.runtime)->instance;
    CHECK_U64(a.s.fires,1); CHECK_U64(tempo_runtime_committed_count(f.runtime),0);
    CHECK_I(tempo_scope_rewind(scope),TEMPO_OK); CHECK_U64(a.s.fires,0);
    CHECK(tempo_runtime_events_delegated(f.runtime)); CHECK_U64(tempo_runtime_peek(f.runtime)->instance,original);
    CHECK_I(tempo_runtime_dispatch_boundary(f.runtime,tag),TEMPO_PROGRESSED);
    CHECK(tempo_runtime_peek(f.runtime)->instance!=invalidated); CHECK_U64(tempo_runtime_peek(f.runtime)->cause,original);
    CHECK_I(tempo_scope_accept(scope),TEMPO_OK); CHECK_U64(tempo_runtime_committed_count(f.runtime),1);
    CHECK_I(run(&f),TEMPO_WAITING); tag=tempo_runtime_peek(f.runtime)->receive;
    CHECK_I(tempo_runtime_dispatch_boundary(f.runtime,tag),TEMPO_PROGRESSED);
    CHECK_I(run(&f),TEMPO_COMPLETE); CHECK_F(b.s.x,.7,1e-12); CHECK_U64(b.s.received,1);
    cleanup(&f,&a,&b);
}
int main(void)
{
    RUN(delegated_scope_replay); RUN(delegated_boundaries); RUN(exact_input_and_same_time_mode); RUN(hidden_early_boundary);
    RUN(registered_source_and_zero_boundary); RUN(history_and_contract_failures); RUN(progress_and_capability_errors);
    return TEST_RESULT();
}
