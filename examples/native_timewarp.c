/* Native single-process Time Warp cascade; compile against public Tempo only. */
#include "tempo/tempo.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
typedef struct { const tempo_adapter_context_t *ctx; int role,value; } component;
static void require(int rc) { if(rc<0) { fprintf(stderr,"Tempo: %s\n",tempo_status_str(rc)); exit(1); } }
static int initialize(void *self,const tempo_adapter_context_t *ctx,tempo_capabilities_v2_t *caps)
{ ((component *)self)->ctx=ctx; return TEMPO_OK; }
static int react(void *self,const tempo_message_t *m)
{
    component *c=self;
    if(!c->role && m->value.scalar.i64) { c->value=(int)m->value.scalar.i64; return TEMPO_OK; }
    c->value=c->role?(int)m->value.scalar.i64:c->value+1;
    if(c->role==2) return TEMPO_OK;
    tempo_payload_t value={.type=TEMPO_TYPE_INT64,.scalar.i64=c->value*(c->role==1?2:1)};
    return tempo_emit(c->ctx,0,m->receive,&value);
}
static int save(void *self,void **out,size_t *bytes)
{ int *p=malloc(sizeof(*p)); if(!p) return TEMPO_ERR_NO_MEMORY; *p=((component *)self)->value; *out=p; *bytes=sizeof(*p); return TEMPO_OK; }
static int restore(void *self,const void *p) { ((component *)self)->value=*(const int *)p; return TEMPO_OK; }
static void release(void *self,void *p) { free(p); }
int main(int argc,char **argv)
{
    bool reference=false,anti_first=false,duplicates=false;
    for(int i=1;i<argc;i++) {
        if(!strcmp(argv[i],"--reference")) reference=true;
        else if(!strcmp(argv[i],"--anti-first")) anti_first=true;
        else if(!strcmp(argv[i],"--duplicates")) duplicates=true;
        else { fprintf(stderr,"usage: %s [--reference] [--anti-first] [--duplicates]\n",argv[0]); return 2; }
    }
    tempo_federation_spec_t *spec=tempo_spec_new(); if(!spec) return 1;
    require(tempo_spec_set_policy(spec,reference?"event":"time_warp")); require(tempo_spec_set_end_time(spec,20*TEMPO_NS_PER_MS));
    const char *names[]={"B","C","D"};
    for(unsigned i=0;i<3;i++) { uint32_t id; require(tempo_spec_add_participant(spec,names[i],"native-cascade",&id));
        require(tempo_spec_add_port(spec,id,"in",TEMPO_PORT_INPUT,TEMPO_TYPE_INT64,0,NULL));
        require(tempo_spec_add_port(spec,id,"out",TEMPO_PORT_OUTPUT,TEMPO_TYPE_INT64,0,NULL)); }
    tempo_connection_config_t connection={TEMPO_V2_INIT(tempo_connection_config_t),.kind=TEMPO_COMM_EVENT,.delay=TEMPO_NS_PER_MS};
    require(tempo_spec_connect(spec,"B.out","C.in",&connection,NULL)); require(tempo_spec_connect(spec,"C.out","D.in",&connection,NULL));
    tempo_plan_t *plan=tempo_compile(spec,NULL); tempo_spec_free(spec); if(!plan) return 1;
    tempo_runtime_config_t runtime_config={TEMPO_V2_INIT(tempo_runtime_config_t),.end=20*TEMPO_NS_PER_MS,.work_budget=1,.max_microsteps=32,.max_payload=128,.max_pending=128};
    tempo_runtime_t *runtime=tempo_runtime_new(plan,&runtime_config); if(!runtime) { tempo_plan_free(plan); return 1; }
    tempo_adapter_t adapter={TEMPO_V2_INIT(tempo_adapter_t),.name="native-cascade",
        .capabilities={TEMPO_V2_INIT(tempo_capabilities_v2_t),.resolution=1,
            .features=TEMPO_FEATURE_EVENT|TEMPO_FEATURE_REGISTERED_WORK|TEMPO_FEATURE_RESTORE_COMPLETE|TEMPO_FEATURE_REPLAYABLE|TEMPO_FEATURE_STAGED_EFFECTS},
        .initialize=initialize,.event=react,.save_state=save,.restore_state=restore,.release_state=release};
    component parts[3]={0}; for(unsigned i=0;i<3;i++) { parts[i].role=i; require(tempo_runtime_bind(runtime,i,&adapter,&parts[i])); }
    tempo_payload_t input={.type=TEMPO_TYPE_INT64,.scalar.i64=0}; require(tempo_runtime_inject(runtime,0,0,tempo_tag(10*TEMPO_NS_PER_MS,0),&input));
    input.scalar.i64=10; require(tempo_runtime_inject(runtime,0,0,tempo_tag(5*TEMPO_NS_PER_MS,0),&input));
    tempo_timewarp_delay_t delays[]={
        {.source=TEMPO_ID_ANY,.destination=0,.receive={5*TEMPO_NS_PER_MS,0,0},.delay_turns=30},
        {.source=0,.destination=1,.receive={11*TEMPO_NS_PER_MS,0,0},.delay_turns=80}};
    tempo_timewarp_stats_t stats={0};
    tempo_timewarp_config_t config={TEMPO_V2_INIT(tempo_timewarp_config_t),.max_records=256,.max_frames=256,.max_bytes=1048576,
        .max_lead=20*TEMPO_NS_PER_MS,.forward_batch=4,.duplicate_positive=duplicates?2:0,.duplicate_negative=duplicates?2:0,
        .delays=delays,.delay_count=anti_first?2:1,.statistics=&stats};
    int rc=tempo_runtime_start(runtime,reference?tempo_event_policy():tempo_timewarp_policy(),reference?NULL:&config);
    size_t observed=0; unsigned sink_count=0; bool wrong=false;
    while(rc==TEMPO_PROGRESSED) {
        rc=tempo_runtime_progress(runtime);
        while(observed<tempo_runtime_committed_count(runtime)) {
            const tempo_message_t *m=tempo_runtime_committed_event(runtime,observed++);
            if(m->destination==2) { printf("committed sink: %lld at %llu ns\n",(long long)m->value.scalar.i64,(unsigned long long)m->receive.time); sink_count++; wrong|=m->value.scalar.i64!=22; }
        }
    }
    if(rc!=TEMPO_COMPLETE) fprintf(stderr,"%s\n",tempo_runtime_error(runtime));
    tempo_runtime_stats_t native=tempo_runtime_statistics(runtime);
    printf("B=%d C=%d D=%d; rollbacks=%llu cancellations=%llu anti-before-positive=%llu peak-history=%llu bytes\n",
        parts[0].value,parts[1].value,parts[2].value,(unsigned long long)native.rollbacks,(unsigned long long)stats.cancellations,
        (unsigned long long)stats.anti_before_positive,(unsigned long long)stats.peak_bytes);
    bool passed=rc==TEMPO_COMPLETE && parts[0].value==11 && parts[1].value==11 && parts[2].value==22 && sink_count==1 && !wrong &&
        (reference || (native.rollbacks>0 && stats.cancellations>0));
    tempo_runtime_free(runtime); tempo_plan_free(plan); return passed?0:1;
}
