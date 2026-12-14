/* x'=u; a timestamped input at 0.3 s changes u from zero to one. */
#include <tempo/tempo.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
typedef struct { double x,u; tempo_time_t time,input_time; unsigned events; } state;
typedef struct { const tempo_adapter_context_t *context; state state; } integrator;
static int initialize(void *self,const tempo_adapter_context_t *context,tempo_capabilities_v2_t *actual)
{
    integrator *m=self; m->context=context; m->state.time=context->start.time;
    context->outputs[0].scalar.f64=0;
    return TEMPO_OK;
}
static int advance(void *self,const tempo_time_grant_t *grant,tempo_step_result_t *result)
{
    integrator *m=self;
    double gain=m->context->n_inputs>1?m->context->inputs[1].scalar.f64:1;
    m->state.x+=(grant->allowed.time-m->state.time)*1e-9*m->state.u*gain;
    m->state.time=grant->allowed.time; m->context->outputs[0].scalar.f64=m->state.x;
    *result=(tempo_step_result_t){.request_id=grant->request_id,.reached=grant->allowed,
        .phase=TEMPO_PRE_EVENT,.reason=TEMPO_TARGET_REACHED};
    return TEMPO_OK;
}
static int boundary(void *self,tempo_tag_t tag) { return TEMPO_OK; /* No autonomous events. */ }
static int event(void *self,const tempo_message_t *message)
{
    integrator *m=self;
    if (m->state.time!=message->receive.time) return TEMPO_ERR_TIME_REGRESSION;
    m->state.u=message->value.scalar.f64; m->state.input_time=message->receive.time; m->state.events++;
    return TEMPO_OK;
}
static int save(void *self,void **token,size_t *bytes)
{
    state *copy=malloc(sizeof(*copy)); if (!copy) return TEMPO_ERR_NO_MEMORY;
    *copy=((integrator *)self)->state; *token=copy; *bytes=sizeof(*copy); return TEMPO_OK;
}
static int restore(void *self,const void *token) { ((integrator *)self)->state=*(const state *)token; return TEMPO_OK; }
static void release(void *self,void *token) { free(token); }
static const tempo_adapter_t adapter={TEMPO_V2_INIT(tempo_adapter_t),.name="event-controlled-integrator",
    .capabilities={TEMPO_V2_INIT(tempo_capabilities_v2_t),.resolution=1,
        .features=TEMPO_FEATURE_VARIABLE_STEP|TEMPO_FEATURE_PRE_EVENT|TEMPO_FEATURE_EVENT|
            TEMPO_FEATURE_BOUNDARY_EVENTS|TEMPO_FEATURE_RESTORE_COMPLETE|TEMPO_FEATURE_STAGED_EFFECTS|TEMPO_FEATURE_CONSTANT_INPUT},
    .initialize=initialize,.advance=advance,.event=event,.boundary=boundary,
    .save_state=save,.restore_state=restore,.release_state=release};
int main(int argc,char **argv)
{
    bool adaptive=false,nested=false,mixed=false;
    for (int i=1;i<argc;i++) {
        if (!strcmp(argv[i],"--adaptive")) adaptive=true;
        else if (!strcmp(argv[i],"--nested")) nested=true;
        else if (!strcmp(argv[i],"--mixed")) mixed=nested=true;
        else { fprintf(stderr,"usage: native_hybrid [--adaptive] [--nested] [--mixed]\n"); return 2; }
    }
    tempo_federation_spec_t *spec=tempo_spec_new(); tempo_plan_t *plan=NULL; tempo_runtime_t *runtime=NULL;
    integrator model={0}; int result=1; uint32_t id;
    if (!spec) return 1;
#define REQUIRE(call) do { if ((call)<0) goto cleanup; } while (0)
    REQUIRE(tempo_spec_set_policy(spec,"hybrid")); REQUIRE(tempo_spec_set_end_time(spec,1000000000));
    REQUIRE(tempo_spec_add_participant(spec,"x","event-controlled-integrator",&id));
    REQUIRE(tempo_spec_add_port(spec,id,"command",TEMPO_PORT_INPUT,TEMPO_TYPE_FLOAT64,0,NULL));
    if (mixed) REQUIRE(tempo_spec_add_port(spec,id,"gain",TEMPO_PORT_INPUT,TEMPO_TYPE_FLOAT64,0,NULL));
    REQUIRE(tempo_spec_add_port(spec,id,"x",TEMPO_PORT_OUTPUT,TEMPO_TYPE_FLOAT64,0,NULL));
    tempo_diagnostics_t diagnostic; plan=tempo_compile(spec,&diagnostic);
    if (!plan) { fprintf(stderr,"%s\n",diagnostic.message); goto cleanup; }
    tempo_runtime_config_t configuration={TEMPO_V2_INIT(tempo_runtime_config_t),.end=1000000000,
        .work_budget=8,.max_microsteps=100,.max_pending=128,.max_payload=1024};
    runtime=tempo_runtime_new(plan,&configuration); if (!runtime) goto cleanup;
    REQUIRE(tempo_runtime_bind(runtime,id,&adapter,&model));
    tempo_hybrid_config_t hybrid={TEMPO_V2_INIT(tempo_hybrid_config_t),.max_boundary_retries=16,
        .numerical={TEMPO_V2_INIT(tempo_numerical_config_t),.step=1000000000,
            .step_control=adaptive?TEMPO_STEP_DOUBLING:TEMPO_STEP_FIXED,.min_step=2,.max_step=1000000000,
            .max_retries=16,.error_absolute_tolerance=1e-8}};
    if (nested) {
        uint32_t order=0;
        tempo_hybrid_config_t local=hybrid;
        local.numerical.step=100000000; local.numerical.step_control=TEMPO_STEP_FIXED;
        local.numerical.coupling=TEMPO_GAUSS_SEIDEL; local.numerical.order=&order; local.numerical.order_count=1;
        REQUIRE(tempo_runtime_start(runtime,tempo_hybrid_policy(),&local));
        for (unsigned level=0;level<2;level++) {
            tempo_runtime_t *parent=tempo_runtime_new(plan,&configuration); if (!parent) goto cleanup;
            tempo_boundary_map_t maps[]={{0,0,0},{1,0,1}};
            tempo_communication_kind_t kinds[]={TEMPO_COMM_EVENT,TEMPO_COMM_SAMPLED};
            tempo_composite_config_t composition={TEMPO_V2_INIT(tempo_composite_config_t),
                .inputs=maps,.outputs=maps,.n_inputs=mixed?2:1,.n_outputs=1,.max_progress_calls=10000};
            if ((mixed?tempo_hybrid_composite_bind_mixed(parent,0,runtime,&composition,kinds):tempo_hybrid_composite_bind(parent,0,runtime,&composition))<0) {
                fprintf(stderr,"%s\n",tempo_runtime_error(parent)); tempo_runtime_free(parent); goto cleanup;
            }
            runtime=parent;
            if (!level) REQUIRE(tempo_runtime_start(runtime,tempo_hybrid_policy(),&local));
        }
    }
    tempo_payload_t value={.type=TEMPO_TYPE_FLOAT64,.scalar.f64=1};
    REQUIRE(tempo_runtime_inject(runtime,id,0,tempo_tag(300000000,0),&value));
    REQUIRE(tempo_runtime_start(runtime,tempo_hybrid_policy(),&hybrid));
    if (mixed) {
        tempo_payload_t gain={.type=TEMPO_TYPE_FLOAT64,.scalar.f64=2};
        tempo_sample_provenance_t held={.sample={0,0},.interval_end=1000000000,
            .rule=TEMPO_SAMPLE_CONSTANT,.valid=1};
        REQUIRE(tempo_runtime_bind_sample(runtime,id,1,&gain,&held));
    }
    if (tempo_runtime_run(runtime)!=TEMPO_COMPLETE) goto cleanup;
    printf("x=%.9f reached=%llu ns input=%llu ns events=%u\n",model.state.x,
        (unsigned long long)model.state.time,(unsigned long long)model.state.input_time,model.state.events);
    result=fabs(model.state.x-(mixed?1.4:.7))>1e-12 || model.state.time!=1000000000 || model.state.input_time!=300000000 || model.state.events!=1;
cleanup:
    if (result && runtime) fprintf(stderr,"%s\n",tempo_runtime_error(runtime));
    tempo_runtime_free(runtime); tempo_plan_free(plan); tempo_spec_free(spec); return result;
}
