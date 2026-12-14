/* Two native periodic components with explicit sampled holding. */
#include <tempo/tempo.h>
#include <stdio.h>

typedef struct {
    const tempo_adapter_context_t *context;
    double value, samples[8];
    tempo_time_t times[8];
    unsigned count;
} component;
static int initialize(void *self, const tempo_adapter_context_t *context, tempo_capabilities_v2_t *actual)
{
    component *c = self; c->context = context;
    context->outputs[0].scalar.f64 = c->value;
    return TEMPO_OK;
}
static int activate(void *self, tempo_tag_t tag)
{
    component *c = self;
    if (c->count == 8) return TEMPO_ERR_OVERFLOW;
    c->times[c->count] = tag.time;
    c->samples[c->count++] = c->context->inputs[0].scalar.f64;
    c->context->outputs[0].scalar.f64 = ++c->value;
    return TEMPO_OK;
}
static const tempo_adapter_t adapter = { TEMPO_V2_INIT(tempo_adapter_t), .name="periodic-component",
    .capabilities={TEMPO_V2_INIT(tempo_capabilities_v2_t),.resolution=1,
        .features=TEMPO_FEATURE_PERIODIC | TEMPO_FEATURE_REGISTERED_WORK | TEMPO_FEATURE_CONSTANT_INPUT},
    .initialize=initialize,.activate=activate };
int main(void)
{
    tempo_federation_spec_t *spec=tempo_spec_new();
    tempo_plan_t *plan=NULL; tempo_runtime_t *runtime=NULL;
    component a={.value=1},b={.value=2}; uint32_t a_id,b_id;
    int result=1;
    if (!spec) return 1;
#define REQUIRE(call) do { if ((call)<0) goto cleanup; } while (0)
    REQUIRE(tempo_spec_set_policy(spec,"periodic"));
    REQUIRE(tempo_spec_set_end_time(spec,8000000));
    REQUIRE(tempo_spec_add_participant(spec,"A","periodic-component",&a_id));
    REQUIRE(tempo_spec_add_participant(spec,"B","periodic-component",&b_id));
    for (uint32_t id=0;id<2;id++) {
        REQUIRE(tempo_spec_add_port(spec,id,"in",TEMPO_PORT_INPUT,TEMPO_TYPE_FLOAT64,0,NULL));
        REQUIRE(tempo_spec_add_port(spec,id,"out",TEMPO_PORT_OUTPUT,TEMPO_TYPE_FLOAT64,0,NULL));
    }
    tempo_connection_config_t connection={TEMPO_V2_INIT(tempo_connection_config_t),
        .kind=TEMPO_COMM_SAMPLED,.sampling=TEMPO_SAMPLE_CONSTANT,.delay=0};
    REQUIRE(tempo_spec_connect(spec,"A.out","B.in",&connection,NULL));
    REQUIRE(tempo_spec_connect(spec,"B.out","A.in",&connection,NULL));
    tempo_diagnostics_t diagnostic;
    plan=tempo_compile(spec,&diagnostic);
    if (!plan) { fprintf(stderr,"%s\n",diagnostic.message); goto cleanup; }
    tempo_runtime_config_t configuration={TEMPO_V2_INIT(tempo_runtime_config_t),.end=8000000,
        .work_budget=4,.max_microsteps=100,.max_payload=1024,.max_pending=100};
    runtime=tempo_runtime_new(plan,&configuration);
    if (!runtime) goto cleanup;
    REQUIRE(tempo_runtime_bind(runtime,a_id,&adapter,&a));
    REQUIRE(tempo_runtime_bind(runtime,b_id,&adapter,&b));
    tempo_activation_t activations[]={ {.participant=a_id,.period=1000000,.phase=0},
        {.participant=b_id,.period=4000000,.phase=0} };
    tempo_periodic_config_t periodic={TEMPO_V2_INIT(tempo_periodic_config_t),
        .activations=activations,.count=2,.sample_phase=TEMPO_SAMPLE_BEFORE_INSTANT};
    REQUIRE(tempo_runtime_start(runtime,tempo_periodic_policy(),&periodic));
    if (tempo_runtime_run(runtime)!=TEMPO_COMPLETE) goto cleanup;
    printf("A ticks=%u; B ticks=%u; B samples=%.0f,%.0f\n",a.count,b.count,b.samples[0],b.samples[1]);
    if (a.count!=8 || b.count!=2 || b.samples[0]!=1 || b.samples[1]!=5) goto cleanup;
    for (unsigned i=0;i<a.count;i++) if (a.times[i]!=i*1000000) goto cleanup;
    for (unsigned i=0;i<b.count;i++) if (b.times[i]!=i*4000000) goto cleanup;
    result=0;
cleanup:
    if (result && runtime) fprintf(stderr,"%s\n",tempo_runtime_error(runtime));
    tempo_runtime_free(runtime); tempo_plan_free(plan); tempo_spec_free(spec);
    return result;
}
