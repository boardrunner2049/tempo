/* Setup and reporting only; all steps and FMU callbacks run in native policies. */
#include "tempo/tempo.h"
#include "tempo/fmi.h"
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
/* Integration probe using public trial services; production examples below use
 * the ordinary built-in numerical/conservative directors. */
static int requirements(const void *cfg,tempo_policy_requirements_t *out)
{
    *out=(tempo_policy_requirements_t){TEMPO_V2_INIT(tempo_policy_requirements_t),
        .participant_features=TEMPO_FEATURE_RESTORE_COMPLETE|TEMPO_FEATURE_VARIABLE_STEP|
            TEMPO_FEATURE_PRE_EVENT|TEMPO_FEATURE_STAGED_EFFECTS|TEMPO_FEATURE_CONSTANT_INPUT};
    return TEMPO_OK;
}
static int validate(tempo_runtime_t *r,const void *cfg) {return TEMPO_OK;}
static int create(tempo_runtime_t *r,const void *cfg,void **state) {*state=r;return TEMPO_OK;}
static int progress(void *state,uint32_t budget) {return TEMPO_WAITING;}
static int reset(void *state) {return TEMPO_OK;}
static void destroy(void *state) {}
static const tempo_policy_t probe={TEMPO_V2_INIT(tempo_policy_t),.name="fmi-replay-probe",
    .describe_requirements=requirements,.validate=validate,.create=create,.progress=progress,.reset=reset,.destroy=destroy};
static int replay(tempo_runtime_t *r)
{
    for(unsigned step=1;step<=10;step++) {
        tempo_trial_t *trial=NULL;tempo_step_result_t reached;tempo_payload_t first,second;
        int rc=tempo_trial_begin(r,(tempo_time_t)step*100000000,&trial);if(rc<0)return rc;
        rc=tempo_trial_advance(trial,0,&reached);
        if(rc==TEMPO_OK)rc=tempo_runtime_value(r,0,TEMPO_PORT_OUTPUT,0,&first);
        if(rc==TEMPO_OK)rc=tempo_trial_rewind(trial);
        if(rc==TEMPO_OK)rc=tempo_trial_advance(trial,0,&reached);
        if(rc==TEMPO_OK)rc=tempo_runtime_value(r,0,TEMPO_PORT_OUTPUT,0,&second);
        if(rc==TEMPO_OK && (first.scalar.f64!=second.scalar.f64 || reached.reached.time!=(tempo_time_t)step*100000000))rc=TEMPO_ERR_PARTICIPANT;
        if(rc<0) {tempo_trial_discard(trial);return rc;}
        rc=tempo_trial_accept(trial);if(rc<0) {tempo_trial_discard(trial);return rc;}
    }
    return TEMPO_OK;
}
int main(int argc,char **argv)
{
    if(argc<2 || argc>3 || (argc==3 && strcmp(argv[2],"conservative") && strcmp(argv[2],"replay"))) {fprintf(stderr,"usage: %s EXTRACTED_DAHLQUIST_FMU [conservative|replay]\n",argv[0]);return 2;}
    bool conservative=argc==3 && !strcmp(argv[2],"conservative"), do_replay=argc==3 && !strcmp(argv[2],"replay");
    tempo_fmi_config_t config={TEMPO_V2_INIT(tempo_fmi_config_t),.directory=argv[1],.replay_safe=1,
        .max_event_iterations=100,.checkpoint_budget=1048576,.time_tolerance_ns=0.001};
    tempo_fmi_t *f=NULL;char error[512];int rc=tempo_fmi_open(&config,&f,error,sizeof(error));
    if(rc<0) {fprintf(stderr,"%s\n",error);return 1;}
    tempo_federation_spec_t *s=tempo_spec_new();uint32_t id;tempo_plan_t *p=NULL;tempo_runtime_t *r=NULL;bool bound=false;
#define TRY(x) do {rc=(x);if(rc<0)goto done;} while(0)
    TRY(tempo_spec_set_policy(s,do_replay?"external":conservative?"conservative":"numerical"));TRY(tempo_spec_set_end_time(s,1000000000));
    TRY(tempo_spec_add_participant(s,"reference","fmi3",&id));TRY(tempo_fmi_add_ports(f,s,id));
    p=tempo_compile(s,NULL);if(!p) {rc=TEMPO_ERR_CONFIG;goto done;}
    tempo_runtime_config_t cfg={TEMPO_V2_INIT(tempo_runtime_config_t),.end=1000000000,.work_budget=4,
        .max_microsteps=32,.max_pending=128,.max_payload=128};
    r=tempo_runtime_new(p,&cfg);if(!r) {rc=TEMPO_ERR_NO_MEMORY;goto done;}
    TRY(tempo_runtime_bind(r,0,tempo_fmi_adapter(f),f));bound=true;
    tempo_numerical_config_t policy={TEMPO_V2_INIT(tempo_numerical_config_t),.coupling=TEMPO_JACOBI,.step=100000000};
    tempo_conservative_config_t coordination={TEMPO_V2_INIT(tempo_conservative_config_t),.window=100000000,.stall_limit=100};
    TRY(tempo_runtime_start(r,do_replay?&probe:conservative?tempo_conservative_policy():tempo_numerical_policy(),conservative?(const void *)&coordination:(const void *)&policy));TRY(do_replay?replay(r):tempo_runtime_run(r));
    tempo_payload_t value;tempo_progress_state_t clocks;tempo_capabilities_v2_t caps;
    TRY(tempo_runtime_value(r,0,TEMPO_PORT_OUTPUT,0,&value));TRY(tempo_runtime_clocks(r,0,&clocks));TRY(tempo_runtime_capabilities(r,0,&caps));
    /* Reference-FMUs Dahlquist uses explicit Euler with a 0.1 s internal step. */
    double expected=pow(0.9,10);
    printf("reached_ns=%llu output=%.17g expected=%.17g capabilities=0x%llx\n",
        (unsigned long long)clocks.reached.reached.time,value.scalar.f64,expected,(unsigned long long)caps.features);
    rc=clocks.reached.reached.time==1000000000 && fabs(value.scalar.f64-expected)<1e-12?TEMPO_OK:TEMPO_ERR_PARTICIPANT;
done:
    if(rc<0)fprintf(stderr,"FMI %s; runtime %s (code %d)\n",tempo_fmi_error(f),r?tempo_runtime_error(r):"setup",rc);
    tempo_runtime_free(r);if(!bound)tempo_fmi_free(f);tempo_plan_free(p);tempo_spec_free(s);return rc<0?1:0;
}
