#include "tempo/tempo.h"
#include "tempo/fmi.h"
#include "tempo_test.h"
#define OK(x) CHECK_I((x),TEMPO_OK)
static void run(const char *directory,const char *kind)
{
    tempo_fmi_config_t fc={TEMPO_V2_INIT(tempo_fmi_config_t),.directory=directory,.replay_safe=1,
        .max_event_iterations=32,.checkpoint_budget=4096,.time_tolerance_ns=0.001};
    char error[512];tempo_fmi_t *f=NULL;int rc=tempo_fmi_open(&fc,&f,error,sizeof(error));
    if(!strcmp(kind,"array")) {CHECK_I(rc,TEMPO_ERR_UNSUPPORTED);CHECK(strstr(error,"arrays"));return;}
    if(rc<0) {fprintf(stderr,"%s\n",error);CHECK_I(rc,TEMPO_OK);return;}
    tempo_federation_spec_t *s=tempo_spec_new();uint32_t id;
    OK(tempo_spec_set_policy(s,"hybrid"));OK(tempo_spec_set_end_time(s,1000000000));
    OK(tempo_spec_add_participant(s,"model","fmi",&id));OK(tempo_fmi_add_ports(f,s,id));
    tempo_plan_t *p=tempo_compile(s,NULL);CHECK(p);tempo_spec_free(s);
    tempo_runtime_config_t cfg={TEMPO_V2_INIT(tempo_runtime_config_t),.end=1000000000,.work_budget=1,
        .max_microsteps=32,.max_payload=128,.max_pending=128};
    tempo_runtime_t *r=tempo_runtime_new(p,&cfg);CHECK(r);OK(tempo_runtime_bind(r,0,tempo_fmi_adapter(f),f));
    tempo_hybrid_config_t policy={TEMPO_V2_INIT(tempo_hybrid_config_t),.max_boundary_retries=16,
        .numerical={TEMPO_V2_INIT(tempo_numerical_config_t),.step=1000000000,.coupling=TEMPO_JACOBI}};
    rc=tempo_runtime_start(r,tempo_hybrid_policy(),&policy);
    if(!strcmp(kind,"no_state")) {CHECK_I(rc,TEMPO_ERR_UNSUPPORTED);CHECK(strstr(tempo_runtime_error(r),"RESTORE_COMPLETE"));}
    else {
        OK(rc);if(rc==TEMPO_OK)rc=tempo_runtime_run(r);
        if(!strcmp(kind,"overshoot")) {CHECK_I(rc,TEMPO_ERR_PARTICIPANT);CHECK(strstr(tempo_fmi_error(f),"outside grant"));}
        else {
            if(rc!=TEMPO_COMPLETE)fprintf(stderr,"FMI: %s; runtime: %s\n",tempo_fmi_error(f),tempo_runtime_error(r));
            CHECK_I(rc,TEMPO_COMPLETE);tempo_payload_t value;OK(tempo_runtime_value(r,0,TEMPO_PORT_OUTPUT,0,&value));
            CHECK_F(value.scalar.f64,0.7,1e-12);CHECK_U64(tempo_runtime_committed_count(r),1);
            const tempo_message_t *m=tempo_runtime_committed_event(r,0);
            if(m) {CHECK_U64(m->receive.time,300000000);CHECK(m->receive.microstep>0);}
            tempo_progress_state_t clocks;OK(tempo_runtime_clocks(r,0,&clocks));CHECK_U64(clocks.reached.reached.time,1000000000);
            CHECK(tempo_runtime_statistics(r).checkpoints>0);
        }
    }
    tempo_runtime_free(r);tempo_plan_free(p);
}
int main(int argc,char **argv)
{
    if(argc!=2)return 2;
    const char *cases[]={"normal","short_false","overshoot","no_state","array"};
    for(unsigned i=0;i<5;i++) {char directory[4096];snprintf(directory,sizeof(directory),"%s/%s",argv[1],cases[i]);run(directory,cases[i]);}
    return TEST_RESULT();
}
