/* A numerical child director inside a numerical composite participant. */
#include <tempo/tempo.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

typedef struct {
    const tempo_adapter_context_t *context;
    double value;
    tempo_time_t time;
} integrator;
typedef struct { double value; tempo_time_t time; } state;
static int initialize(void *self, const tempo_adapter_context_t *ctx, tempo_capabilities_v2_t *actual)
{
    integrator *m = self; m->context = ctx; m->time = ctx->start.time;
    ctx->outputs[0].scalar.f64 = m->value;
    return TEMPO_OK;
}
static int advance(void *self, const tempo_time_grant_t *grant, tempo_step_result_t *result)
{
    integrator *m = self;
    m->value += (grant->allowed.time - m->time) * 1e-9 * m->context->inputs[0].scalar.f64;
    m->time = grant->allowed.time;
    m->context->outputs[0].scalar.f64 = m->value;
    *result = (tempo_step_result_t){ .request_id = grant->request_id, .reached = grant->allowed,
        .phase = TEMPO_PRE_EVENT, .reason = TEMPO_TARGET_REACHED };
    return TEMPO_OK;
}
static int save(void *self, void **token, size_t *bytes)
{
    integrator *m = self; state *s = malloc(sizeof(*s));
    if (!s) return TEMPO_ERR_NO_MEMORY;
    *s = (state){ m->value, m->time }; *token = s; *bytes = sizeof(*s);
    return TEMPO_OK;
}
static int restore(void *self, const void *token)
{
    integrator *m = self; const state *s = token;
    m->value = s->value; m->time = s->time;
    return TEMPO_OK;
}
static void release(void *self, void *token) { free(token); }
static const tempo_adapter_t adapter = { TEMPO_V2_INIT(tempo_adapter_t), .name = "integrator",
    .capabilities = { TEMPO_V2_INIT(tempo_capabilities_v2_t), .resolution = 1,
        .features = TEMPO_FEATURE_VARIABLE_STEP | TEMPO_FEATURE_PRE_EVENT | TEMPO_FEATURE_CONSTANT_INPUT |
            TEMPO_FEATURE_RESTORE_COMPLETE | TEMPO_FEATURE_STAGED_EFFECTS },
    .initialize = initialize, .advance = advance, .save_state = save,
    .restore_state = restore, .release_state = release };
int main(int argc,char **argv)
{
    bool gs=argc==2 && !strcmp(argv[1],"--gauss-seidel");
    if (argc>1 && !gs) { fprintf(stderr,"usage: native_composition [--gauss-seidel]\n"); return 2; }
    tempo_federation_spec_t *spec[2]={tempo_spec_new(),tempo_spec_new()};
    tempo_plan_t *plan[2]={0}; tempo_runtime_t *child=NULL,*parent=NULL;
    integrator a={.value=1},b={.value=2}; int result=1;
    if (!spec[0] || !spec[1]) goto cleanup;
#define REQUIRE(call) do { if ((call)<0) goto cleanup; } while (0)
    for (unsigned level=0;level<2;level++) {
        REQUIRE(tempo_spec_set_end_time(spec[level],500000000)); REQUIRE(tempo_spec_set_policy(spec[level],"numerical"));
        if (!level) {
            for (uint32_t i=0;i<2;i++) {
                uint32_t id; REQUIRE(tempo_spec_add_participant(spec[level],i?"body":"motor","integrator",&id));
                REQUIRE(tempo_spec_add_port(spec[level],id,"in",TEMPO_PORT_INPUT,TEMPO_TYPE_FLOAT64,0,NULL));
                REQUIRE(tempo_spec_add_port(spec[level],id,"out",TEMPO_PORT_OUTPUT,TEMPO_TYPE_FLOAT64,0,NULL));
            }
            tempo_connection_config_t link={TEMPO_V2_INIT(tempo_connection_config_t),.kind=TEMPO_COMM_SAMPLED,.sampling=TEMPO_SAMPLE_CONSTANT};
            REQUIRE(tempo_spec_connect(spec[level],"motor.out","body.in",&link,NULL));
            REQUIRE(tempo_spec_connect(spec[level],"body.out","motor.in",&link,NULL));
        } else {
            uint32_t id; REQUIRE(tempo_spec_add_participant(spec[level],"plant","composite",&id));
            REQUIRE(tempo_spec_add_port(spec[level],id,"motor",TEMPO_PORT_OUTPUT,TEMPO_TYPE_FLOAT64,0,NULL));
            REQUIRE(tempo_spec_add_port(spec[level],id,"body",TEMPO_PORT_OUTPUT,TEMPO_TYPE_FLOAT64,0,NULL));
        }
        tempo_diagnostics_t diagnostic; plan[level]=tempo_compile(spec[level],&diagnostic);
        if (!plan[level]) { fprintf(stderr,"%s\n",diagnostic.message); goto cleanup; }
    }
    tempo_runtime_config_t config={TEMPO_V2_INIT(tempo_runtime_config_t),.end=500000000,
        .work_budget=1,.max_microsteps=100,.max_pending=128,.max_payload=128};
    child=tempo_runtime_new(plan[0],&config); parent=tempo_runtime_new(plan[1],&config);
    if (!child || !parent) goto cleanup;
    REQUIRE(tempo_runtime_bind(child,0,&adapter,&a)); REQUIRE(tempo_runtime_bind(child,1,&adapter,&b));
    uint32_t order[]={0,1};
    tempo_numerical_config_t local={TEMPO_V2_INIT(tempo_numerical_config_t),.step=500000000,
        .coupling=gs?TEMPO_GAUSS_SEIDEL:TEMPO_JACOBI,.order=order,.order_count=2};
    REQUIRE(tempo_runtime_start(child,tempo_numerical_policy(),&local));
    tempo_boundary_map_t outputs[]={{0,0,0},{1,1,0}};
    tempo_composite_config_t composite={TEMPO_V2_INIT(tempo_composite_config_t),.outputs=outputs,.n_outputs=2,.max_progress_calls=1000};
    REQUIRE(tempo_composite_bind(parent,0,child,&composite)); child=NULL; /* Parent now owns it. */
    tempo_numerical_config_t outer={TEMPO_V2_INIT(tempo_numerical_config_t),.step=500000000};
    REQUIRE(tempo_runtime_start(parent,tempo_numerical_policy(),&outer));
    if (tempo_runtime_run(parent)!=TEMPO_COMPLETE) goto cleanup;
    tempo_payload_t motor,body;
    REQUIRE(tempo_runtime_value(parent,0,TEMPO_PORT_OUTPUT,0,&motor));
    REQUIRE(tempo_runtime_value(parent,0,TEMPO_PORT_OUTPUT,1,&body));
    printf("child=%s motor=%.9f body=%.9f reached=%llu ns\n",gs?"gauss_seidel":"jacobi",
        motor.scalar.f64,body.scalar.f64,(unsigned long long)a.time);
    result=fabs(motor.scalar.f64-2)>1e-12 || fabs(body.scalar.f64-(gs?3:2.5))>1e-12 || a.time!=500000000 || b.time!=500000000;
cleanup:
    if (result && parent) fprintf(stderr,"%s\n",tempo_runtime_error(parent));
    if (result && child) fprintf(stderr,"%s\n",tempo_runtime_error(child));
    tempo_runtime_free(parent); tempo_runtime_free(child);
    for (unsigned i=0;i<2;i++) { tempo_plan_free(plan[i]); tempo_spec_free(spec[i]); }
    return result;
}
