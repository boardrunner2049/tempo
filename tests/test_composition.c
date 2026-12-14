#include "tempo/tempo.h"
#include "tempo_test.h"
#define OK(call) CHECK_I((call),TEMPO_OK)
typedef struct { tempo_time_t time; double x; } state;
typedef struct { const tempo_adapter_context_t *ctx; state state; double initial; tempo_sample_provenance_t observed; unsigned saves,releases,advances,destroyed; } integrator;
static int initialize(void *self,const tempo_adapter_context_t *ctx,tempo_capabilities_v2_t *caps)
{
    integrator *m=self; m->ctx=ctx; m->state=(state){.time=ctx->start.time,.x=m->initial}; ctx->outputs[0].scalar.f64=m->initial; return TEMPO_OK;
}
static int advance(void *self,const tempo_time_grant_t *g,tempo_step_result_t *result)
{
    integrator *m=self; m->advances++; m->observed=m->ctx->input_provenance[0];
    m->state.x+=(double)(g->allowed.time-m->state.time)*1e-9*m->ctx->inputs[0].scalar.f64;
    m->state.time=g->allowed.time; m->ctx->outputs[0].scalar.f64=m->state.x;
    *result=(tempo_step_result_t){.request_id=g->request_id,.reached=g->allowed,.phase=TEMPO_PRE_EVENT,.reason=TEMPO_TARGET_REACHED};
    return TEMPO_OK;
}
static int save(void *self,void **token,size_t *bytes)
{
    integrator *m=self; state *s=malloc(sizeof(*s)); if (!s) return TEMPO_ERR_NO_MEMORY;
    *s=m->state; *token=s; *bytes=sizeof(*s); m->saves++; return TEMPO_OK;
}
static int restore(void *self,const void *token) { ((integrator *)self)->state=*(const state *)token; return TEMPO_OK; }
static void release(void *self,void *token) { ((integrator *)self)->releases++; free(token); }
static int reset(void *self)
{
    integrator *m=self; m->state=(state){.time=m->ctx->start.time,.x=m->initial}; m->ctx->outputs[0].scalar.f64=m->initial; return TEMPO_OK;
}
static void destroy(void *self) { ((integrator *)self)->destroyed++; }
static const tempo_adapter_t adapter={TEMPO_V2_INIT(tempo_adapter_t),.name="integrator",
    .capabilities={TEMPO_V2_INIT(tempo_capabilities_v2_t),.resolution=1,
        .features=TEMPO_FEATURE_VARIABLE_STEP|TEMPO_FEATURE_PRE_EVENT|TEMPO_FEATURE_CONSTANT_INPUT|
            TEMPO_FEATURE_RESTORE_COMPLETE|TEMPO_FEATURE_STAGED_EFFECTS|TEMPO_FEATURE_RESET},
    .initialize=initialize,.advance=advance,.save_state=save,.restore_state=restore,.release_state=release,.reset=reset,.destroy=destroy};
static tempo_plan_t *plans[256]; static unsigned nplans;
static tempo_runtime_t *make_runtime(unsigned count,bool connected)
{
    tempo_federation_spec_t *spec=tempo_spec_new(); OK(tempo_spec_set_end_time(spec,500000000)); OK(tempo_spec_set_policy(spec,"external"));
    for (uint32_t i=0;i<count;i++) {
        uint32_t id; char name[16]; snprintf(name,sizeof(name),"p%u",i);
        OK(tempo_spec_add_participant(spec,name,"model",&id));
        OK(tempo_spec_add_port(spec,id,"in",TEMPO_PORT_INPUT,TEMPO_TYPE_FLOAT64,0,NULL));
        OK(tempo_spec_add_port(spec,id,"out",TEMPO_PORT_OUTPUT,TEMPO_TYPE_FLOAT64,0,NULL));
    }
    if (connected) {
        tempo_connection_config_t connection={TEMPO_V2_INIT(tempo_connection_config_t),.kind=TEMPO_COMM_SAMPLED,.sampling=TEMPO_SAMPLE_CONSTANT};
        OK(tempo_spec_connect(spec,"p0.out","p1.in",&connection,NULL)); OK(tempo_spec_connect(spec,"p1.out","p0.in",&connection,NULL));
    }
    tempo_diagnostics_t d; tempo_plan_t *plan=tempo_compile(spec,&d); CHECK(plan); plans[nplans++]=plan; tempo_spec_free(spec);
    tempo_runtime_config_t cfg={TEMPO_V2_INIT(tempo_runtime_config_t),.end=500000000,.work_budget=1,
        .max_microsteps=100,.max_pending=128,.max_payload=128};
    tempo_runtime_t *r=tempo_runtime_new(plan,&cfg); CHECK(r); return r;
}
static void start(tempo_runtime_t *r,tempo_coupling_t coupling,bool iteration,tempo_time_t step)
{
    uint32_t order[]={0,1}; uint32_t n=tempo_plan_n_participants(tempo_runtime_plan(r));
    tempo_numerical_config_t cfg={TEMPO_V2_INIT(tempo_numerical_config_t),.coupling=coupling,.step=step,.iterative=iteration,
        .max_iterations=100,.absolute_tolerance=1e-10,.relative_tolerance=1e-10,.order=order,.order_count=n};
    OK(tempo_runtime_start(r,tempo_numerical_policy(),&cfg));
}
static void attach(tempo_runtime_t *parent,uint32_t id,tempo_runtime_t *child)
{
    tempo_boundary_map_t map={.parent_port=0,.child_participant=0,.child_port=0};
    tempo_composite_config_t cfg={TEMPO_V2_INIT(tempo_composite_config_t),.inputs=&map,.outputs=&map,.n_inputs=1,.n_outputs=1,.max_progress_calls=10000};
    OK(tempo_composite_bind(parent,id,child,&cfg));
}
static tempo_runtime_t *chain(integrator *m,unsigned depth)
{
    tempo_runtime_t *r=make_runtime(1,false); OK(tempo_runtime_bind(r,0,&adapter,m));
    start(r,TEMPO_JACOBI,false,250000000);
    for (unsigned i=1;i<depth;i++) {
        tempo_runtime_t *parent=make_runtime(1,false); attach(parent,0,r);
        /* Alternate directors without touching the integrator implementation. */
        start(parent,i%2?TEMPO_GAUSS_SEIDEL:TEMPO_JACOBI,false,250000000); r=parent;
    }
    return r;
}
static void numerical_hierarchy(unsigned depth,tempo_coupling_t coupling,bool iterative)
{
    integrator a={.initial=1},b={.initial=2}; tempo_runtime_t *root=make_runtime(2,true);
    if (!depth) { OK(tempo_runtime_bind(root,0,&adapter,&a)); OK(tempo_runtime_bind(root,1,&adapter,&b)); }
    else { attach(root,0,chain(&a,depth)); attach(root,1,chain(&b,depth)); }
    start(root,coupling,iterative,500000000);
    for (unsigned repeat=0;repeat<2;repeat++) {
        CHECK(tempo_runtime_run(root)==TEMPO_COMPLETE);
        CHECK_F(a.state.x,iterative?8./3.:2,1e-8);
        CHECK_F(b.state.x,iterative?10./3.:coupling==TEMPO_JACOBI?2.5:3,1e-8);
        CHECK_U64(a.state.time,500000000); CHECK_U64(b.state.time,500000000);
        if (!iterative) {
            CHECK(a.observed.valid); CHECK(b.observed.valid);
            CHECK_U64(a.observed.sample.time,0);
            CHECK_U64(b.observed.sample.time,coupling==TEMPO_JACOBI?0:500000000);
        }
        CHECK_U64(a.saves,a.releases); CHECK_U64(b.saves,b.releases);
        CHECK_U64(tempo_runtime_statistics(root).state_bytes,0);
        if (!repeat) OK(tempo_runtime_reset(root));
    }
    tempo_runtime_free(root); CHECK_U64(a.destroyed,1); CHECK_U64(b.destroyed,1);
    CHECK_U64(a.saves,a.releases); CHECK_U64(b.saves,b.releases);
}
static void local_director(tempo_coupling_t coupling)
{
    integrator a={.initial=1},b={.initial=2};
    tempo_runtime_t *child=make_runtime(2,true);
    OK(tempo_runtime_bind(child,0,&adapter,&a)); OK(tempo_runtime_bind(child,1,&adapter,&b));
    start(child,coupling,false,500000000);
    tempo_federation_spec_t *spec=tempo_spec_new(); uint32_t id;
    OK(tempo_spec_set_policy(spec,"numerical")); OK(tempo_spec_set_end_time(spec,500000000));
    OK(tempo_spec_add_participant(spec,"plant","composite",&id));
    OK(tempo_spec_add_port(spec,id,"a",TEMPO_PORT_OUTPUT,TEMPO_TYPE_FLOAT64,0,NULL));
    OK(tempo_spec_add_port(spec,id,"b",TEMPO_PORT_OUTPUT,TEMPO_TYPE_FLOAT64,0,NULL));
    tempo_diagnostics_t diagnostic; tempo_plan_t *plan=tempo_compile(spec,&diagnostic); CHECK(plan); plans[nplans++]=plan; tempo_spec_free(spec);
    tempo_runtime_config_t cfg={TEMPO_V2_INIT(tempo_runtime_config_t),.end=500000000,.work_budget=1,
        .max_microsteps=100,.max_pending=128,.max_payload=128};
    tempo_runtime_t *parent=tempo_runtime_new(plan,&cfg); CHECK(parent);
    tempo_boundary_map_t outputs[]={{0,0,0},{1,1,0}};
    tempo_composite_config_t composite={TEMPO_V2_INIT(tempo_composite_config_t),.outputs=outputs,.n_outputs=2,.max_progress_calls=1000};
    OK(tempo_composite_bind(parent,0,child,&composite)); start(parent,TEMPO_JACOBI,false,500000000);
    CHECK(tempo_runtime_run(parent)==TEMPO_COMPLETE);
    tempo_payload_t v; OK(tempo_runtime_value(parent,0,TEMPO_PORT_OUTPUT,1,&v));
    CHECK_F(v.scalar.f64,coupling==TEMPO_JACOBI?2.5:3,1e-12);
    CHECK_F(a.state.x,2,1e-12); CHECK_U64(a.saves,a.releases); CHECK_U64(b.saves,b.releases);
    tempo_runtime_free(parent); CHECK_U64(a.destroyed,1); CHECK_U64(b.destroyed,1);
}
static int empty_describe(const void *cfg,tempo_policy_requirements_t *req)
{
    *req=(tempo_policy_requirements_t){TEMPO_V2_INIT(tempo_policy_requirements_t),.communication_kinds=1u<<TEMPO_COMM_SAMPLED}; return TEMPO_OK;
}
static int empty_validate(tempo_runtime_t *r,const void *cfg) { return TEMPO_OK; }
static int empty_create(tempo_runtime_t *r,const void *cfg,void **self) { *self=r; return TEMPO_OK; }
static int empty_progress(void *self,uint32_t budget) { return TEMPO_WAITING; }
static int empty_reset(void *self) { return TEMPO_OK; }
static void empty_destroy(void *self) {}
static int empty_save(void *self,void **token,size_t *bytes) { *token=malloc(1); *bytes=1; return *token?TEMPO_OK:TEMPO_ERR_NO_MEMORY; }
static int empty_restore(void *self,const void *token) { return TEMPO_OK; }
static void empty_release(void *self,void *token) { free(token); }
static void missing_restore(void)
{
    integrator leaf={.initial=1}; tempo_runtime_t *child=make_runtime(1,false),*parent=make_runtime(1,false);
    tempo_adapter_t limited=adapter; limited.capabilities.features&=~TEMPO_FEATURE_RESTORE_COMPLETE;
    OK(tempo_runtime_bind(child,0,&limited,&leaf));
    tempo_policy_t policy={TEMPO_V2_INIT(tempo_policy_t),.name="external",.describe_requirements=empty_describe,
        .validate=empty_validate,.create=empty_create,.progress=empty_progress,.reset=empty_reset,.destroy=empty_destroy,
        .save_state=empty_save,.restore_state=empty_restore,.release_state=empty_release};
    OK(tempo_runtime_start(child,&policy,NULL)); attach(parent,0,child);
    tempo_capabilities_v2_t caps; OK(tempo_runtime_capabilities(parent,0,&caps)); CHECK(!(caps.features&TEMPO_FEATURE_RESTORE_COMPLETE));
    tempo_numerical_config_t nc={TEMPO_V2_INIT(tempo_numerical_config_t),.step=500000000};
    CHECK(tempo_runtime_start(parent,tempo_numerical_policy(),&nc)==TEMPO_ERR_UNSUPPORTED);
    CHECK(strstr(tempo_runtime_error(parent),"RESTORE_COMPLETE")); CHECK_U64(leaf.advances,0);
    tempo_runtime_free(parent); CHECK_U64(leaf.destroyed,1);
}
static void budget_cleanup(void)
{
    integrator leaf={.initial=1}; tempo_runtime_t *child=chain(&leaf,1),*parent=make_runtime(1,false);
    tempo_boundary_map_t map={0,0,0}; tempo_composite_config_t cfg={TEMPO_V2_INIT(tempo_composite_config_t),
        .inputs=&map,.outputs=&map,.n_inputs=1,.n_outputs=1,.max_progress_calls=1};
    OK(tempo_composite_bind(parent,0,child,&cfg)); start(parent,TEMPO_JACOBI,false,500000000);
    tempo_payload_t input={.type=TEMPO_TYPE_FLOAT64,.scalar.f64=2};
    tempo_sample_provenance_t provenance={.sample={0,0,0},.interval_start=0,.interval_end=500000000,
        .rule=TEMPO_SAMPLE_CONSTANT,.valid=1};
    OK(tempo_runtime_bind_sample(parent,0,0,&input,&provenance));
    CHECK(tempo_runtime_run(parent)==TEMPO_ERR_STATE); CHECK(strstr(tempo_runtime_error(parent),"budget"));
    CHECK_U64(leaf.state.time,0); CHECK_F(leaf.state.x,1,0); CHECK_U64(leaf.saves,leaf.releases);
    tempo_runtime_free(parent); CHECK_U64(leaf.destroyed,1);
}
static void active_trial_cleanup(void)
{
    integrator leaf={.initial=1}; tempo_runtime_t *root=chain(&leaf,3);
    tempo_scope_t *scope; tempo_trial_t *trial;
    OK(tempo_scope_begin(root,&scope)); OK(tempo_trial_begin(root,250000000,&trial));
    /* Trial-owned descendant checkpoints must retire before outer scopes. */
    tempo_runtime_free(root); CHECK_U64(leaf.saves,leaf.releases); CHECK_U64(leaf.destroyed,1);
}
static void ownership_and_depth(void)
{
    integrator leaf={.initial=1}; tempo_runtime_t *child=chain(&leaf,1),*parent=make_runtime(1,false),*other=make_runtime(1,false);
    attach(parent,0,child);
    tempo_boundary_map_t map={0,0,0}; tempo_composite_config_t cfg={TEMPO_V2_INIT(tempo_composite_config_t),
        .inputs=&map,.outputs=&map,.n_inputs=1,.n_outputs=1,.max_progress_calls=10000};
    CHECK(tempo_composite_bind(other,0,child,&cfg)==TEMPO_ERR_STATE);
    tempo_runtime_free(other); CHECK_U64(leaf.destroyed,0); tempo_runtime_free(parent); CHECK_U64(leaf.destroyed,1);
    integrator deep={.initial=1}; child=chain(&deep,64); parent=make_runtime(1,false);
    CHECK(tempo_composite_bind(parent,0,child,&cfg)==TEMPO_ERR_OVERFLOW); tempo_runtime_free(parent);
    tempo_payload_t input={.type=TEMPO_TYPE_FLOAT64,.scalar.f64=1};
    tempo_sample_provenance_t provenance={.sample={0,0,0},.interval_end=500000000,.rule=TEMPO_SAMPLE_CONSTANT,.valid=1};
    OK(tempo_runtime_bind_sample(child,0,0,&input,&provenance)); CHECK(tempo_runtime_run(child)==TEMPO_COMPLETE);
    CHECK_F(deep.state.x,1.5,1e-12); CHECK_U64(deep.saves,deep.releases);
    tempo_runtime_free(child); CHECK_U64(deep.destroyed,1);
}
static void invalid_mapping(void)
{
    integrator leaf={.initial=1}; tempo_runtime_t *child=chain(&leaf,1),*parent=make_runtime(1,false);
    tempo_boundary_map_t inputs[]={{0,0,0},{0,0,0}},output={0,0,0};
    tempo_composite_config_t cfg={TEMPO_V2_INIT(tempo_composite_config_t),.inputs=inputs,.outputs=&output,
        .n_inputs=2,.n_outputs=1,.max_progress_calls=100};
    CHECK(tempo_composite_bind(parent,0,child,&cfg)==TEMPO_ERR_CONFIG);
    CHECK(strstr(tempo_runtime_error(parent),"mapping")); tempo_runtime_free(parent); CHECK_U64(leaf.destroyed,0);
    tempo_runtime_free(child); CHECK_U64(leaf.destroyed,1);
}
int main(void)
{
    numerical_hierarchy(0,TEMPO_JACOBI,false);
    numerical_hierarchy(1,TEMPO_JACOBI,false);
    numerical_hierarchy(3,TEMPO_GAUSS_SEIDEL,false);
    numerical_hierarchy(6,TEMPO_JACOBI,true);
    numerical_hierarchy(3,TEMPO_GAUSS_SEIDEL,true);
    local_director(TEMPO_JACOBI); local_director(TEMPO_GAUSS_SEIDEL);
    missing_restore(); budget_cleanup(); active_trial_cleanup(); ownership_and_depth(); invalid_mapping();
    for (unsigned i=0;i<nplans;i++) tempo_plan_free(plans[i]);
    return TEST_RESULT();
}
