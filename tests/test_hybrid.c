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
    bool unresolved,overshoot,no_boundary_cap,interval_export,check_sample;
    tempo_tag_t observed_sample;
    unsigned advances,probes,saves,releases,export_copies;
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
    if (m->check_sample) {
        const tempo_sample_provenance_t *p=&m->ctx->input_provenance[2];
        CHECK(p->valid); CHECK_I(p->rule,TEMPO_SAMPLE_CONSTANT);
        CHECK(p->interval_start<=m->s.time); CHECK(p->interval_end>=target);
        m->observed_sample=p->sample;
    }
    if (!m->source) m->s.x+=(double)(target-m->s.time)*1e-9*(m->coupled ? m->ctx->inputs[2].scalar.f64 : m->s.u);
    m->s.time=target; if (target>m->max_reached) m->max_reached=target; output(m);
    *result=(tempo_step_result_t){.request_id=grant->request_id,.reached=tempo_tag(target,0),
        .phase=TEMPO_PRE_EVENT,.reason=found||m->unresolved?TEMPO_EVENT:TEMPO_TARGET_REACHED};
    if (m->unresolved) return TEMPO_OK;
    if (found && m->interval_export) {
        m->s.fired=true; m->s.fires++; m->s.u=1; output(m);
        tempo_payload_t value={.type=TEMPO_TYPE_FLOAT64,.scalar.f64=m->history_variant?(double)m->advances:1};
        for (unsigned i=0;i<(m->export_copies?m->export_copies:1);i++) {
            int rc=tempo_emit(m->ctx,0,tempo_tag(target,0),&value); if (rc<0) return rc;
        }
        return TEMPO_OK;
    }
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
static unsigned composite_depth;
static uint32_t parent_pending_limit=128;
static bool direct_source,direct_sink,child_iterative,child_self_coupling,mixed_inputs;
static tempo_plan_t *child_plans[128]; static unsigned n_child_plans;
static tempo_runtime_t *child_runtime(const char *name,tempo_time_t end)
{
    tempo_federation_spec_t *spec=tempo_spec_new(); uint32_t id;
    CHECK_I(tempo_spec_set_policy(spec,"hybrid"),TEMPO_OK); CHECK_I(tempo_spec_set_end_time(spec,end),TEMPO_OK);
    CHECK_I(tempo_spec_add_participant(spec,name,"fixture",&id),TEMPO_OK);
    CHECK_I(tempo_spec_add_port(spec,id,"timer",TEMPO_PORT_INPUT,TEMPO_TYPE_INT64,0,NULL),TEMPO_OK);
    CHECK_I(tempo_spec_add_port(spec,id,"command",TEMPO_PORT_INPUT,TEMPO_TYPE_FLOAT64,0,NULL),TEMPO_OK);
    CHECK_I(tempo_spec_add_port(spec,id,"sample",TEMPO_PORT_INPUT,TEMPO_TYPE_FLOAT64,0,NULL),TEMPO_OK);
    CHECK_I(tempo_spec_add_port(spec,id,"out",TEMPO_PORT_OUTPUT,TEMPO_TYPE_FLOAT64,0,NULL),TEMPO_OK);
    if (child_self_coupling && strcmp(name,"wrapper")) {
        CHECK_I(tempo_spec_add_port(spec,id,"unused",TEMPO_PORT_INPUT,TEMPO_TYPE_FLOAT64,0,NULL),TEMPO_OK);
        char from[64],to[64]; snprintf(from,sizeof(from),"%s.out",name); snprintf(to,sizeof(to),"%s.sample",name);
        tempo_connection_config_t connection={TEMPO_V2_INIT(tempo_connection_config_t),.kind=TEMPO_COMM_SAMPLED,.sampling=TEMPO_SAMPLE_CONSTANT};
        CHECK_I(tempo_spec_connect(spec,from,to,&connection,NULL),TEMPO_OK);
    }
    tempo_diagnostics_t diagnostic; tempo_plan_t *plan=tempo_compile(spec,&diagnostic); CHECK(plan); tempo_spec_free(spec);
    child_plans[n_child_plans++]=plan;
    tempo_runtime_config_t cfg={TEMPO_V2_INIT(tempo_runtime_config_t),.end=end,.work_budget=1,.max_microsteps=32,.max_pending=128,.max_payload=1024};
    tempo_runtime_t *r=tempo_runtime_new(plan,&cfg); CHECK(r); return r;
}
static void bind_hybrid_child(tempo_runtime_t *parent,uint32_t id,tempo_runtime_t *child)
{
    tempo_boundary_map_t inputs[]={{0,0,0},{1,0,1},{2,0,2}},output={0,0,0};
    if (tempo_plan_n_inputs(tempo_runtime_plan(child),0)==4) inputs[2].child_port=3;
    tempo_composite_config_t cfg={TEMPO_V2_INIT(tempo_composite_config_t),.inputs=inputs,.n_inputs=3,
        .outputs=&output,.n_outputs=1,.max_progress_calls=10000};
    tempo_communication_kind_t kinds[]={TEMPO_COMM_EVENT,TEMPO_COMM_EVENT,TEMPO_COMM_SAMPLED};
    CHECK_I(mixed_inputs?tempo_hybrid_composite_bind_mixed(parent,id,child,&cfg,kinds):tempo_hybrid_composite_bind(parent,id,child,&cfg),TEMPO_OK);
    tempo_capabilities_v2_t caps; CHECK_I(tempo_runtime_capabilities(parent,id,&caps),TEMPO_OK);
    CHECK(!!(caps.features&TEMPO_FEATURE_CONSTANT_INPUT)==mixed_inputs);
    tempo_bound_t bound; CHECK_I(tempo_runtime_activity_bound(parent,id,&bound),TEMPO_OK);
    CHECK(!bound.known); /* A wrapper clock cannot prove an external output bound. */
}
static void bind_model(tempo_runtime_t *root,uint32_t id,const tempo_adapter_t *leaf_adapter,model *m,tempo_time_t end)
{
    if (!composite_depth || (m->source?direct_source:direct_sink)) { CHECK_I(tempo_runtime_bind(root,id,leaf_adapter,m),TEMPO_OK); return; }
    tempo_runtime_t *child=child_runtime(tempo_plan_participant_name(tempo_runtime_plan(root),id),end);
    CHECK_I(tempo_runtime_bind(child,0,leaf_adapter,m),TEMPO_OK);
    uint32_t child_order=0;
    tempo_hybrid_config_t cfg={TEMPO_V2_INIT(tempo_hybrid_config_t),.max_boundary_retries=16,
        .numerical={TEMPO_V2_INIT(tempo_numerical_config_t),.step=end/2,.coupling=TEMPO_GAUSS_SEIDEL,.order=&child_order,.order_count=1,
            .iterative=child_iterative,.max_iterations=100,.absolute_tolerance=1e-10,.relative_tolerance=1e-10}};
    CHECK_I(tempo_runtime_start(child,tempo_hybrid_policy(),&cfg),TEMPO_OK);
    for (unsigned i=1;i<composite_depth;i++) {
        tempo_runtime_t *parent=child_runtime("wrapper",end); bind_hybrid_child(parent,0,child);
        CHECK_I(tempo_runtime_start(parent,tempo_hybrid_policy(),&cfg),TEMPO_OK); child=parent;
    }
    bind_hybrid_child(root,id,child);
}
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
        .max_microsteps=32,.max_pending=parent_pending_limit,.max_payload=1024,.diagnostic_capacity=1000};
    f.runtime=tempo_runtime_new(f.plan,&config); CHECK(f.runtime);
    tempo_adapter_t source_adapter=adapter;
    if (a->no_boundary_cap) source_adapter.capabilities.features &= ~TEMPO_FEATURE_BOUNDARY_EVENTS;
    if (a->registered) {
        source_adapter.advance=NULL; source_adapter.boundary=NULL;
        source_adapter.capabilities.features &= ~(TEMPO_FEATURE_VARIABLE_STEP|TEMPO_FEATURE_PRE_EVENT|TEMPO_FEATURE_EARLY_RETURN|TEMPO_FEATURE_BOUNDARY_EVENTS|TEMPO_FEATURE_CONSTANT_INPUT);
        source_adapter.capabilities.features |= TEMPO_FEATURE_REGISTERED_WORK;
    }
    bind_model(f.runtime,f.source,&source_adapter,a,end);
    bind_model(f.runtime,f.sink,&adapter,b,end);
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
    for (unsigned i=0;i<n_child_plans;i++) tempo_plan_free(child_plans[i]);
    n_child_plans=0;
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
static void nested_hybrid_directors(void)
{
    tempo_semantic_key_t keys[3]; tempo_tag_t productions[3]; uint32_t causes[3];
    const unsigned depths[]={0,1,3};
    for (unsigned delayed=0;delayed<2;delayed++)
    for (unsigned level=0;level<3;level++) for (unsigned reverse=0;reverse<2;reverse++)
    for (unsigned method=0;method<4;method++) {
        composite_depth=depths[level]; tempo_time_t delay=delayed?200000000:0;
        model a={.source=true,.trigger=300000000},b={.trigger=TEMPO_TIME_NEVER,.echo=true};
        fixture f=setup(&a,&b,reverse,delay,1000000000,false); uint32_t order[]={0,1};
        tempo_hybrid_config_t c=configuration(1000000000,order,method&1,method&2);
        CHECK_I(tempo_runtime_start(f.runtime,tempo_hybrid_policy(),&c),TEMPO_OK);
        for (unsigned repeat=0;repeat<2;repeat++) {
            CHECK_I(run(&f),TEMPO_COMPLETE); CHECK_F(b.s.x,delayed?.5:.7,1e-12);
            CHECK_U64(a.s.fires,1); CHECK_U64(b.s.received,1); CHECK_U64(b.s.last.time,300000000+delay);
            CHECK_U64(b.s.last.microstep,delayed?0:2); CHECK_U64(a.s.last.microstep,delayed?1:3);
            CHECK_U64(tempo_runtime_committed_count(f.runtime),3);
            for (unsigned i=0;i<3;i++) {
                const tempo_message_t *m=tempo_runtime_committed_event(f.runtime,i); if (!m) continue;
                uint32_t cause=0;
                for (unsigned j=0;j<i;j++) if (tempo_runtime_committed_event(f.runtime,j)->instance==m->cause) cause=j+1;
                if (!level && !reverse && !method && !repeat) { keys[i]=m->order; productions[i]=m->production; causes[i]=cause; }
                else { CHECK_I(tempo_semantic_key_compare(&keys[i],&m->order),0); CHECK_I(tempo_tag_cmp(productions[i],m->production),0); CHECK_U64(causes[i],cause); }
            }
            if (!repeat) CHECK_I(tempo_runtime_reset(f.runtime),TEMPO_OK);
        }
        cleanup(&f,&a,&b); composite_depth=0;
    }
}
static void interval_exports(void)
{
    for (unsigned delayed=0;delayed<2;delayed++)
    for (unsigned depth=1;depth<=3;depth+=2) for (unsigned reverse=0;reverse<2;reverse++)
    for (unsigned placement=0;placement<3;placement++) for (unsigned nested_iteration=0;nested_iteration<2;nested_iteration++)
    for (unsigned method=0;method<4;method++) {
        composite_depth=depth; direct_sink=placement==1; direct_source=placement==2; child_iterative=nested_iteration; child_self_coupling=child_iterative;
        model a={.source=true,.trigger=300000000,.interval_export=true},b={.trigger=TEMPO_TIME_NEVER};
        fixture f=setup(&a,&b,reverse,delayed?200000000:0,1000000000,false); uint32_t order[]={0,1};
        tempo_hybrid_config_t c=configuration(1000000000,order,method&1,method&2);
        /* Unrelated equal-valued ingress must survive every journal rewind. */
        tempo_payload_t value={.type=TEMPO_TYPE_FLOAT64,.scalar.f64=1};
        CHECK_I(tempo_runtime_inject(f.runtime,f.sink,1,tempo_tag(600000000,0),&value),TEMPO_OK);
        uint64_t seed=tempo_runtime_peek(f.runtime)->instance;
        CHECK_I(tempo_runtime_inject(f.runtime,f.sink,1,tempo_tag(800000000,0),&value),TEMPO_OK);
        CHECK_I(tempo_runtime_inject(f.runtime,f.sink,1,tempo_tag(1000000000,0),&value),TEMPO_OK);
        CHECK_I(tempo_runtime_start(f.runtime,tempo_hybrid_policy(),&c),TEMPO_OK);
        CHECK_I(run(&f),TEMPO_COMPLETE); CHECK_F(b.s.x,delayed?.5:.7,1e-12);
        CHECK_U64(b.s.received,3); CHECK_U64(b.s.last.time,800000000);
        CHECK_U64(a.s.fires,1); CHECK_U64(tempo_runtime_committed_count(f.runtime),3);
        const tempo_message_t *first=tempo_runtime_committed_event(f.runtime,0),*second=tempo_runtime_committed_event(f.runtime,1);
        CHECK(first); CHECK(second);
        if (first) { CHECK_U64(first->production.time,300000000); CHECK_U64(first->receive.time,delayed?500000000:300000000); CHECK_U64(first->receive.microstep,delayed?0:1); CHECK(!(first->flags&TEMPO_MESSAGE_PROVISIONAL)); }
        if (second) CHECK_U64(second->instance,seed);
        CHECK(tempo_runtime_peek(f.runtime)); CHECK_U64(tempo_runtime_peek(f.runtime)->receive.time,1000000000);
        CHECK_U64(tempo_runtime_statistics(f.runtime).state_bytes,0);
        cleanup(&f,&a,&b); composite_depth=0; direct_source=direct_sink=child_iterative=child_self_coupling=false;
    }
}
static void interval_export_limits_and_isolation(void)
{
    for (unsigned limited=0;limited<2;limited++) {
        composite_depth=2; parent_pending_limit=limited?1:128;
        model a={.source=true,.trigger=500000000,.interval_export=true,.export_copies=limited?2:1},b={.trigger=TEMPO_TIME_NEVER};
        fixture f=setup(&a,&b,false,0,1000000000,false); uint32_t order[]={0,1};
        tempo_hybrid_config_t c=configuration(500000000,order,false,false);
        CHECK_I(tempo_runtime_start(f.runtime,tempo_hybrid_policy(),&c),TEMPO_OK);
        if (limited) {
            CHECK_I(tempo_runtime_run(f.runtime),TEMPO_ERR_OVERFLOW);
            CHECK(strstr(tempo_runtime_error(f.runtime),"journal limit"));
            CHECK_U64(a.s.time,0); CHECK_U64(b.s.time,0); CHECK_U64(b.s.received,0);
            CHECK_U64(tempo_runtime_committed_count(f.runtime),0); CHECK(tempo_runtime_peek(f.runtime)==NULL);
        } else {
            unsigned calls=0;
            while (!tempo_runtime_peek(f.runtime) && calls++<100) CHECK_I(tempo_runtime_progress_budget(f.runtime,1),TEMPO_PROGRESSED);
            CHECK(tempo_runtime_trial(f.runtime)); CHECK(tempo_runtime_peek(f.runtime));
            tempo_runtime_t *leaf=b.ctx->host;
            const tempo_message_t *pending=tempo_runtime_peek(leaf); CHECK(pending);
            if (pending) CHECK_I(tempo_runtime_dispatch_boundary(leaf,pending->receive),TEMPO_ERR_STATE);
            CHECK_U64(b.s.received,0); CHECK_U64(tempo_runtime_committed_count(f.runtime),0);
            CHECK_I(run(&f),TEMPO_COMPLETE); CHECK_U64(b.s.received,1); CHECK_F(b.s.x,.5,1e-12);
        }
        CHECK_U64(tempo_runtime_statistics(f.runtime).state_bytes,0);
        cleanup(&f,&a,&b); composite_depth=0; parent_pending_limit=128;
    }
}
static void rejected_export_history(void)
{
    composite_depth=3; child_iterative=true; direct_sink=true; child_self_coupling=true;
    model a={.source=true,.trigger=300000000,.interval_export=true,.history_variant=true},b={.trigger=TEMPO_TIME_NEVER};
    fixture f=setup(&a,&b,false,0,1000000000,false); uint32_t order[]={0,1};
    tempo_hybrid_config_t c=configuration(1000000000,order,false,true);
    tempo_payload_t value={.type=TEMPO_TYPE_FLOAT64,.scalar.f64=1};
    CHECK_I(tempo_runtime_inject(f.runtime,f.sink,1,tempo_tag(800000000,0),&value),TEMPO_OK);
    uint64_t seed=tempo_runtime_peek(f.runtime)->instance;
    CHECK_I(tempo_runtime_start(f.runtime,tempo_hybrid_policy(),&c),TEMPO_OK);
    CHECK_I(tempo_runtime_run(f.runtime),TEMPO_ERR_NON_CONVERGENT);
    CHECK(strstr(tempo_runtime_error(f.runtime),"changed exact-event history"));
    CHECK_U64(tempo_runtime_committed_count(f.runtime),0); CHECK_U64(b.s.received,0);
    CHECK_U64(a.s.time,0); CHECK_U64(b.s.time,0);
    CHECK(tempo_runtime_peek(f.runtime)); CHECK_U64(tempo_runtime_peek(f.runtime)->instance,seed);
    CHECK_U64(tempo_runtime_statistics(f.runtime).state_bytes,0);
    cleanup(&f,&a,&b); composite_depth=0; child_iterative=direct_sink=child_self_coupling=false;
}
static void mixed_numerical_boundaries(void)
{
    mixed_inputs=true;
    for (unsigned depth=1;depth<=3;depth+=2) for (unsigned reverse=0;reverse<2;reverse++)
    for (unsigned gs=0;gs<2;gs++) for (unsigned iterative=0;iterative<2;iterative++) {
        composite_depth=depth;
        model a={.initial=1,.trigger=TEMPO_TIME_NEVER,.coupled=true,.check_sample=true};
        model b={.initial=2,.trigger=TEMPO_TIME_NEVER,.coupled=true,.check_sample=true};
        fixture f=setup(&a,&b,reverse,0,500000000,true); uint32_t order[]={0,1};
        tempo_hybrid_config_t c=configuration(500000000,order,false,iterative);
        c.numerical.coupling=gs?TEMPO_GAUSS_SEIDEL:TEMPO_JACOBI;
        CHECK_I(tempo_runtime_start(f.runtime,tempo_hybrid_policy(),&c),TEMPO_OK);
        for (unsigned repeat=0;repeat<2;repeat++) {
            CHECK_I(run(&f),TEMPO_COMPLETE);
            CHECK_F(a.s.x,iterative?8.0/3:gs&&reverse?2.25:2,1e-8);
            CHECK_F(b.s.x,iterative?10.0/3:gs&&!reverse?3:2.5,1e-8);
            CHECK_U64(a.s.time,500000000); CHECK_U64(b.s.time,500000000);
            CHECK_U64(a.observed_sample.time,iterative|| (gs&&reverse)?500000000:0);
            CHECK_U64(b.observed_sample.time,iterative|| (gs&&!reverse)?500000000:0);
            CHECK_U64(tempo_runtime_committed_count(f.runtime),0);
            CHECK_U64(tempo_runtime_statistics(f.runtime).state_bytes,0);
            if (!repeat) CHECK_I(tempo_runtime_reset(f.runtime),TEMPO_OK);
        }
        cleanup(&f,&a,&b);
    }
    composite_depth=3;
    for (unsigned adaptive=0;adaptive<2;adaptive++) {
        model a={.source=true,.trigger=300000000};
        model b={.trigger=TEMPO_TIME_NEVER,.coupled=true,.check_sample=true};
        fixture f=setup(&a,&b,false,0,1000000000,true); uint32_t order[]={0,1};
        tempo_hybrid_config_t c=configuration(1000000000,order,adaptive,false);
        CHECK_I(tempo_runtime_start(f.runtime,tempo_hybrid_policy(),&c),TEMPO_OK);
        CHECK_I(run(&f),TEMPO_COMPLETE); CHECK_F(b.s.x,.7,1e-12);
        CHECK_U64(b.s.last.time,300000000); CHECK_U64(b.s.received,1);
        CHECK_U64(tempo_runtime_statistics(f.runtime).state_bytes,0);
        cleanup(&f,&a,&b);
    }
    composite_depth=0; mixed_inputs=false;
}
static void mixed_boundary_contracts(void)
{
    mixed_inputs=true; composite_depth=2;
    for (unsigned mode=0;mode<4;mode++) {
        model a={.initial=1,.trigger=TEMPO_TIME_NEVER,.coupled=true,.check_sample=true};
        model b={.initial=2,.trigger=TEMPO_TIME_NEVER,.coupled=true,.check_sample=true};
        fixture f=setup(&a,&b,false,0,500000000,false); uint32_t order[]={0,1};
        tempo_payload_t value={.type=TEMPO_TYPE_FLOAT64,.scalar.f64=2};
        tempo_sample_provenance_t provenance={.valid=1,.rule=TEMPO_SAMPLE_CONSTANT,
            .sample={500000000,0},.interval_end=500000000};
        tempo_hybrid_config_t c=configuration(500000000,order,false,false);
        if (mode==0) {
            CHECK_I(tempo_runtime_inject(f.runtime,f.sink,2,tempo_tag(100000000,0),&value),TEMPO_ERR_UNSUPPORTED);
            CHECK(strstr(tempo_runtime_error(f.runtime),"sampled composite boundary"));
        } else {
            CHECK_I(tempo_runtime_start(f.runtime,tempo_hybrid_policy(),&c),TEMPO_OK);
            if (mode==1) {
                CHECK_I(tempo_runtime_bind_sample(f.runtime,f.source,1,&value,&provenance),TEMPO_ERR_UNSUPPORTED);
                CHECK(strstr(tempo_runtime_error(f.runtime),"exact composite boundary"));
            } else {
                if (mode==3) provenance.interval_end=250000000;
                CHECK_I(tempo_runtime_bind_sample(f.runtime,f.source,2,&value,&provenance),TEMPO_OK);
                value.scalar.f64=1;
                CHECK_I(tempo_runtime_bind_sample(f.runtime,f.sink,2,&value,&provenance),TEMPO_OK);
                if (mode==3) {
                    CHECK_I(tempo_runtime_run(f.runtime),TEMPO_ERR_CONFIG);
                    CHECK(strstr(tempo_runtime_error(f.runtime),"does not cover"));
                    CHECK_U64(a.s.time,0); CHECK_U64(b.s.time,0);
                } else {
                    CHECK_I(run(&f),TEMPO_COMPLETE); CHECK_F(a.s.x,2,1e-12); CHECK_F(b.s.x,2.5,1e-12);
                    CHECK_U64(a.observed_sample.time,500000000);
                }
                CHECK_U64(tempo_runtime_committed_count(f.runtime),0);
            }
        }
        cleanup(&f,&a,&b);
    }
    composite_depth=0; mixed_inputs=false;
    for (unsigned mode=0;mode<3;mode++) {
        model a={.trigger=TEMPO_TIME_NEVER};
        tempo_runtime_t *child=child_runtime("leaf",500000000),*parent=child_runtime("wrapper",500000000);
        tempo_adapter_t limited=adapter;
        if (mode==1) limited.capabilities.features&=~TEMPO_FEATURE_CONSTANT_INPUT;
        CHECK_I(tempo_runtime_bind(child,0,&limited,&a),TEMPO_OK);
        uint32_t order=0; tempo_hybrid_config_t hc=configuration(500000000,&order,false,false);
        hc.numerical.order_count=1;
        CHECK_I(tempo_runtime_start(child,tempo_hybrid_policy(),&hc),TEMPO_OK);
        tempo_boundary_map_t inputs[]={{0,0,0},{1,0,1},{2,0,2}},output={0,0,0};
        tempo_composite_config_t cfg={TEMPO_V2_INIT(tempo_composite_config_t),.inputs=inputs,.n_inputs=3,.outputs=&output,.n_outputs=1,.max_progress_calls=10000};
        tempo_communication_kind_t kinds[]={TEMPO_COMM_EVENT,TEMPO_COMM_EVENT,TEMPO_COMM_SAMPLED};
        if (mode==0) kinds[2]=TEMPO_COMM_LEGACY;
        if (mode==2) {
            CHECK_I(tempo_hybrid_composite_bind_mixed(parent,0,child,&cfg,kinds),TEMPO_OK);
            CHECK_I(tempo_runtime_start(parent,tempo_hybrid_policy(),&hc),TEMPO_OK);
            child=parent; parent=child_runtime("outer",500000000);
            kinds[1]=TEMPO_COMM_SAMPLED;
        }
        CHECK_I(tempo_hybrid_composite_bind_mixed(parent,0,child,&cfg,kinds),TEMPO_ERR_UNSUPPORTED);
        CHECK(strstr(tempo_runtime_error(parent),mode==2?"nested boundary kind mismatch":"lacks declared"));
        tempo_runtime_free(parent); tempo_runtime_free(child);
        for (unsigned i=0;i<n_child_plans;i++) tempo_plan_free(child_plans[i]);
        n_child_plans=0;
        CHECK_U64(a.saves,a.releases);
    }
}
int main(void)
{
    RUN(mixed_boundary_contracts); RUN(mixed_numerical_boundaries);
    composite_depth=3; RUN(exact_input_and_same_time_mode); composite_depth=0;
    composite_depth=2; RUN(registered_source_and_zero_boundary); composite_depth=0;
    RUN(rejected_export_history); RUN(interval_export_limits_and_isolation); RUN(interval_exports); RUN(nested_hybrid_directors); RUN(delegated_scope_replay); RUN(delegated_boundaries); RUN(exact_input_and_same_time_mode); RUN(hidden_early_boundary);
    RUN(registered_source_and_zero_boundary); RUN(history_and_contract_failures); RUN(progress_and_capability_errors);
    return TEST_RESULT();
}
