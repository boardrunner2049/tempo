#define _POSIX_C_SOURCE 200809L
#include "tempo/fmi.h"
#include "vendor/fmi3FunctionTypes.h"
#include <libxml/parser.h>
#include <dlfcn.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <ctype.h>
#include <stdarg.h>
#include <limits.h>

typedef struct { char *name; fmi3ValueReference vr; bool input; uint32_t slot; } variable;
#define FUNCTIONS(X) \
 X(InstantiateCoSimulation) X(FreeInstance) X(EnterInitializationMode) X(ExitInitializationMode) \
 X(GetFloat64) X(SetFloat64) X(DoStep) X(Terminate) X(Reset) \
 X(EnterEventMode) X(UpdateDiscreteStates) X(EnterStepMode) X(GetFMUState) X(SetFMUState) X(FreeFMUState)
struct tempo_fmi {
    tempo_adapter_t adapter;
    tempo_fmi_config_t cfg;
    const tempo_adapter_context_t *ctx;
    void *library; fmi3Instance instance;
#define FIELD(n) fmi3##n##TYPE *n;
    FUNCTIONS(FIELD)
#undef FIELD
    variable *variables; uint32_t count, timer_slot;
    char *directory,*token; char error[512];
    bool event_mode, state_support, initialized, failed;
    tempo_time_t time,next_event;
    bool pending,announced,terminated;
};
typedef struct { fmi3FMUState state; tempo_time_t time,next_event; bool pending,announced,terminated; } snapshot;
static int fail(tempo_fmi_t *f,int code,const char *format,...)
{ va_list ap; va_start(ap,format); vsnprintf(f->error,sizeof(f->error),format,ap); va_end(ap); return code; }
static int status(tempo_fmi_t *f,fmi3Status s,const char *operation)
{
    if(s==fmi3OK || s==fmi3Warning) return TEMPO_OK;
    if(s==fmi3Fatal || s==fmi3Error) f->failed=true;
    return fail(f,TEMPO_ERR_PARTICIPANT,"FMI %s returned status %d",operation,s);
}
#define CALL(f,n,...) do { int call_rc=status(f,(f)->n((f)->instance,__VA_ARGS__),#n); if(call_rc<0) return call_rc; } while(0)
#define CALL0(f,n) do { int call_rc=status(f,(f)->n((f)->instance),#n); if(call_rc<0) return call_rc; } while(0)
static char *attribute(xmlNode *n,const char *key)
{ xmlChar *v=xmlGetProp(n,(const xmlChar *)key); char *s=v?strdup((const char *)v):NULL; xmlFree(v); return s; }
static bool flag(xmlNode *n,const char *key)
{ char *v=attribute(n,key); bool yes=v && (!strcmp(v,"true") || !strcmp(v,"1")); free(v); return yes; }
static bool named(xmlNode *n,const char *name) { return n->type==XML_ELEMENT_NODE && !xmlStrcmp(n->name,(const xmlChar *)name); }
static int to_time(tempo_fmi_t *f,double seconds,tempo_time_t *time)
{
    long double ns=(long double)seconds*1000000000.0L, rounded=roundl(ns);
    if(!isfinite(seconds) || ns<0 || rounded>=(long double)TEMPO_TIME_NEVER ||
       fabsl(ns-rounded)>f->cfg.time_tolerance_ns)
        return fail(f,TEMPO_ERR_PARTICIPANT,"FMI time %.17g seconds is not representable in nanoseconds (tolerance %.9g ns)",seconds,f->cfg.time_tolerance_ns);
    *time=(tempo_time_t)rounded; return TEMPO_OK;
}
static int inputs(tempo_fmi_t *f)
{
    for(uint32_t i=0;i<f->count;i++) if(f->variables[i].input) {
        variable *v=&f->variables[i]; double x=f->ctx->inputs[v->slot].scalar.f64;
        if(!isfinite(x)) return fail(f,TEMPO_ERR_PARTICIPANT,"FMI input '%s' is nonfinite",v->name);
        CALL(f,SetFloat64,&v->vr,1,&x,1);
    }
    return TEMPO_OK;
}
static int outputs(tempo_fmi_t *f)
{
    for(uint32_t i=0;i<f->count;i++) if(!f->variables[i].input) {
        variable *v=&f->variables[i]; double x=NAN; CALL(f,GetFloat64,&v->vr,1,&x,1);
        if(!isfinite(x)) return fail(f,TEMPO_ERR_PARTICIPANT,"FMI output '%s' is nonfinite",v->name);
        f->ctx->outputs[v->slot].scalar.f64=x;
    }
    return TEMPO_OK;
}
static int discrete(tempo_fmi_t *f)
{
    fmi3Boolean again=true,stop=false,nominals=false,values=false,defined=false; double next=0;
    for(uint32_t i=0;again;i++) {
        if(i==f->cfg.max_event_iterations) return fail(f,TEMPO_ERR_NON_CONVERGENT,"FMI discrete iteration limit at %llu",(unsigned long long)f->time);
        CALL(f,UpdateDiscreteStates,&again,&stop,&nominals,&values,&defined,&next);
        if(stop) { f->terminated=true; break; }
    }
    f->next_event=TEMPO_TIME_NEVER;
    if(defined && !f->terminated) {
        int rc=to_time(f,next,&f->next_event); if(rc<0) return rc;
        if(f->next_event<=f->time) return fail(f,TEMPO_ERR_PARTICIPANT,"FMI nextEventTime must follow completed discrete update");
    }
    if(!f->terminated) CALL0(f,EnterStepMode);
    f->pending=false; f->announced=false;
    return outputs(f);
}
static int initialize(void *self,const tempo_adapter_context_t *ctx,tempo_capabilities_v2_t *actual)
{
    tempo_fmi_t *f=self; f->ctx=ctx; f->time=ctx->start.time; f->next_event=TEMPO_TIME_NEVER;
    uint32_t ni=0,no=0;
    for(uint32_t i=0;i<f->count;i++) {
        variable *v=&f->variables[i]; const tempo_port_desc_t *ports=v->input?ctx->input_desc:ctx->output_desc;
        uint32_t n=v->input?ctx->n_inputs:ctx->n_outputs; bool found=false;
        for(uint32_t j=0;j<n;j++) if(!strcmp(ports[j].name,v->name) && ports[j].type==TEMPO_TYPE_FLOAT64) { v->slot=j;found=true;break; }
        if(!found) return fail(f,TEMPO_ERR_CONFIG,"FMI missing Float64 port '%s'",v->name);
        if(v->input) ni++; else no++;
    }
    if(f->event_mode) {
        bool found=false;
        for(uint32_t j=0;j<ctx->n_inputs;j++) if(!strcmp(ctx->input_desc[j].name,"__fmi_event") && ctx->input_desc[j].type==TEMPO_TYPE_INT64) {f->timer_slot=j;found=true;}
        if(!found) return fail(f,TEMPO_ERR_CONFIG,"FMI requires private INT64 input __fmi_event");
        ni++;
    }
    if(ni!=ctx->n_inputs || no!=ctx->n_outputs) return fail(f,TEMPO_ERR_CONFIG,"FMI ports do not match XML profile");
    char resources[4096]; if(snprintf(resources,sizeof(resources),"%s/resources/",f->directory)>=(int)sizeof(resources)) return TEMPO_ERR_OVERFLOW;
    f->instance=f->InstantiateCoSimulation(ctx->name,f->token,resources,false,false,f->event_mode,true,NULL,0,NULL,NULL,NULL);
    if(!f->instance) return fail(f,TEMPO_ERR_PARTICIPANT,"FMI instantiation failed");
    double start=(double)f->time*1e-9; tempo_time_t represented; int rc=to_time(f,start,&represented);
    if(rc<0 || represented!=f->time) return fail(f,TEMPO_ERR_PARTICIPANT,"FMI start time loses nanosecond resolution");
    CALL(f,EnterInitializationMode,false,0,start,false,0);
    rc=inputs(f); if(rc<0) return rc;
    CALL0(f,ExitInitializationMode); f->initialized=true;
    return f->event_mode?discrete(f):outputs(f);
}
static int announce(tempo_fmi_t *f,tempo_tag_t tag)
{
    if(f->announced) return TEMPO_OK;
    tempo_tag_t receive; int rc=tempo_tag_after(tag,0,&receive); if(rc<0) return rc;
    tempo_payload_t payload={.type=TEMPO_TYPE_INT64,.scalar.i64=1};
    rc=tempo_schedule_at(f->ctx,f->timer_slot,tag,receive,&payload);
    if(rc==TEMPO_OK) f->announced=true;
    return rc;
}
static int boundary(void *self,tempo_tag_t tag)
{
    tempo_fmi_t *f=self;
    return f->event_mode && (f->pending || f->next_event==f->time)?announce(f,tag):TEMPO_OK;
}
static int advance(void *self,const tempo_time_grant_t *grant,tempo_step_result_t *result)
{
    tempo_fmi_t *f=self; tempo_time_t target=grant->allowed.time;
    if(target<=f->time || f->pending || f->terminated) return fail(f,TEMPO_ERR_STATE,"FMI advance requires positive duration and completed event handling");
    if(f->next_event<target) target=f->next_event;
    int rc=inputs(f); if(rc<0) return rc;
    double start=(double)f->time*1e-9,step=(double)(target-f->time)*1e-9,last=NAN;
    fmi3Boolean event=false,stop=false,early=false;
    /* false is deliberate: an outer region may retain earlier checkpoints. */
    CALL(f,DoStep,start,step,false,&event,&stop,&early,&last);
    tempo_time_t reached; rc=to_time(f,last,&reached); if(rc<0) return rc;
    if(reached<f->time || reached>target) return fail(f,TEMPO_ERR_PARTICIPANT,"FMI reached %llu outside grant [%llu,%llu] (earlyReturn=%d)",
        (unsigned long long)reached,(unsigned long long)f->time,(unsigned long long)target,early);
    if(event && !f->event_mode) return fail(f,TEMPO_ERR_PARTICIPANT,"FMI requested unavailable Event Mode");
    f->time=reached; f->pending=event || f->next_event==reached; f->terminated=stop;
    rc=outputs(f); if(rc<0) return rc;
    *result=(tempo_step_result_t){.request_id=grant->request_id,.reached=tempo_tag(reached,0),.phase=TEMPO_PRE_EVENT,
        .reason=stop?TEMPO_FINISHED:(f->pending || reached<grant->allowed.time?TEMPO_EVENT:TEMPO_TARGET_REACHED)};
    if(f->pending && !stop) return announce(f,tempo_tag(reached,0));
    return TEMPO_OK;
}
static int react(void *self,const tempo_message_t *message)
{
    tempo_fmi_t *f=self;
    if(!f->event_mode || f->terminated || message->receive.time!=f->time) return TEMPO_ERR_STATE;
    if(message->destination_port==f->timer_slot && (!f->announced || message->value.scalar.i64!=1))
        return fail(f,TEMPO_ERR_PARTICIPANT,"FMI invalid private boundary event");
    CALL0(f,EnterEventMode);
    int rc=inputs(f); if(rc<0) return rc;
    return discrete(f);
}
static int save(void *self,void **token,size_t *bytes)
{
    tempo_fmi_t *f=self; snapshot *s=calloc(1,sizeof(*s)); if(!s) return TEMPO_ERR_NO_MEMORY;
    int rc=status(f,f->GetFMUState(f->instance,&s->state),"GetFMUState");
    if(rc<0) { if(s->state) f->FreeFMUState(f->instance,&s->state);free(s);return rc; }
    s->time=f->time;s->next_event=f->next_event;s->pending=f->pending;s->announced=f->announced;s->terminated=f->terminated;
    *token=s;*bytes=(size_t)f->cfg.checkpoint_budget;return TEMPO_OK;
}
static int restore(void *self,const void *token)
{
    tempo_fmi_t *f=self; const snapshot *s=token; CALL(f,SetFMUState,s->state);
    f->time=s->time;f->next_event=s->next_event;f->pending=s->pending;f->announced=s->announced;f->terminated=s->terminated;
    return TEMPO_OK;
}
static void release(void *self,void *token)
{ tempo_fmi_t *f=self; snapshot *s=token; f->FreeFMUState(f->instance,&s->state);free(s); }
void tempo_fmi_free(tempo_fmi_t *f)
{
    if(!f) return;
    if(f->instance) { if(f->initialized && !f->failed) f->Terminate(f->instance); f->FreeInstance(f->instance); }
    if(f->library) dlclose(f->library);
    for(uint32_t i=0;i<f->count;i++) free(f->variables[i].name);
    free(f->variables);free(f->directory);free(f->token);free(f);
}
static void destroy(void *self) { tempo_fmi_free(self); }
const tempo_adapter_t *tempo_fmi_adapter(const tempo_fmi_t *f) { return f?&f->adapter:NULL; }
const char *tempo_fmi_error(const tempo_fmi_t *f) { return f?f->error:"invalid FMI handle"; }
int tempo_fmi_add_ports(const tempo_fmi_t *f,tempo_federation_spec_t *s,uint32_t id)
{
    if(!f || !s) return TEMPO_ERR_INVALID_ARG;
    for(uint32_t i=0;i<f->count;i++) { const variable *v=&f->variables[i];
        int rc=tempo_spec_add_port(s,id,v->name,v->input?TEMPO_PORT_INPUT:TEMPO_PORT_OUTPUT,TEMPO_TYPE_FLOAT64,0,NULL);if(rc<0)return rc; }
    return f->event_mode?tempo_spec_add_port(s,id,"__fmi_event",TEMPO_PORT_INPUT,TEMPO_TYPE_INT64,0,NULL):TEMPO_OK;
}
static int load_description(tempo_fmi_t *f)
{
    char path[4096]; if(snprintf(path,sizeof(path),"%s/modelDescription.xml",f->directory)>=(int)sizeof(path)) return TEMPO_ERR_OVERFLOW;
    xmlDoc *doc=xmlReadFile(path,NULL,XML_PARSE_NONET|XML_PARSE_NOBLANKS);
    if(!doc) return fail(f,TEMPO_ERR_CONFIG,"cannot read FMI modelDescription.xml");
    int rc=TEMPO_ERR_UNSUPPORTED; xmlNode *root=xmlDocGetRootElement(doc),*cs=NULL,*variables=NULL;
    char *version=root?attribute(root,"fmiVersion"):NULL,*identifier=NULL;
    if(doc->intSubset || doc->extSubset || !root || !named(root,"fmiModelDescription") || !version || strncmp(version,"3.0",3)) {
        fail(f,rc,"requires FMI 3.0 XML without DTD");goto done;
    }
    f->token=attribute(root,"instantiationToken");
    for(xmlNode *n=root->children;n;n=n->next) {if(named(n,"CoSimulation")) cs=n;if(named(n,"ModelVariables")) variables=n;}
    if(!cs || !variables || !f->token || flag(cs,"needsExecutionTool") || !flag(cs,"canHandleVariableCommunicationStepSize")) {
        fail(f,rc,"FMI profile requires standalone variable-step CoSimulation and instantiationToken");goto done;
    }
    identifier=attribute(cs,"modelIdentifier");
    if(!identifier || !*identifier) {fail(f,rc,"missing FMI modelIdentifier");goto done;}
    for(char *c=identifier;*c;c++) if(!(isalnum((unsigned char)*c) || *c=='_')) {fail(f,rc,"invalid FMI modelIdentifier");goto done;}
    f->event_mode=flag(cs,"hasEventMode");
    if(!f->event_mode && flag(cs,"mightReturnEarlyFromDoStep")) {fail(f,rc,"early-event FMU requires Event Mode for pre-event boundaries");goto done;}
    f->state_support=flag(cs,"canGetAndSetFMUState");
    for(xmlNode *n=variables->children;n;n=n->next) if(n->type==XML_ELEMENT_NODE) {
        char *causality=attribute(n,"causality");
        if(causality && !strcmp(causality,"independent")) {
            char *unit=attribute(n,"unit"); bool bad=unit && strcmp(unit,"s"); free(unit);
            if(bad) {free(causality);fail(f,rc,"FMI time unit must be seconds");goto done;}
        }
        bool in=causality && !strcmp(causality,"input"),out=causality && !strcmp(causality,"output");
        char *variability=attribute(n,"variability");
        bool discrete_input=in && variability && strcmp(variability,"continuous");free(variability);
        bool unsupported=discrete_input || named(n,"Clock") || (causality && !strcmp(causality,"structuralParameter"));
        for(xmlNode *d=n->children;d;d=d->next) if(named(d,"Dimension")) unsupported=true;
        if(unsupported || ((in||out) && !named(n,"Float64"))) {free(causality);fail(f,rc,"FMI profile supports scalar Float64 ports, no clocks/arrays/structural parameters");goto done;}
        free(causality); if(!in && !out) continue;
        char *name=attribute(n,"name"),*vr=attribute(n,"valueReference"),*end=NULL;
        unsigned long long number=vr?strtoull(vr,&end,10):ULLONG_MAX;
        if(!name || !*name || !strcmp(name,"__fmi_event") || !vr || !*vr || !end || *end || number>UINT32_MAX || f->count==4096) {
            free(name);free(vr);fail(f,rc,"invalid or excessive FMI scalar ports");goto done;
        }
        free(vr);
        for(uint32_t i=0;i<f->count;i++) if(!strcmp(name,f->variables[i].name) || number==f->variables[i].vr) {
            free(name);fail(f,rc,"duplicate FMI port name/valueReference");goto done;
        }
        variable *grown=realloc(f->variables,(f->count+1)*sizeof(*grown));
        if(!grown) {free(name);rc=TEMPO_ERR_NO_MEMORY;goto done;}
        f->variables=grown;f->variables[f->count++]=(variable){.name=name,.vr=(uint32_t)number,.input=in};
    }
#if defined(__linux__) && defined(__x86_64__)
    const char *platform="x86_64-linux";
#elif defined(__linux__) && defined(__aarch64__)
    const char *platform="aarch64-linux";
#else
    const char *platform="unsupported";
#endif
    if(snprintf(path,sizeof(path),"%s/binaries/%s/%s.so",f->directory,platform,identifier)>=(int)sizeof(path)) {rc=TEMPO_ERR_OVERFLOW;goto done;}
    f->library=dlopen(path,RTLD_NOW|RTLD_LOCAL);
    if(!f->library) {fail(f,rc,"cannot load FMI binary: %s",dlerror());goto done;}
    /* POSIX specifies dlsym conversion; memcpy avoids aliasing function pointer
     * storage through a void** and uses the official typed signatures. */
#define LOAD(n) do { void *symbol=dlsym(f->library,"fmi3" #n); _Static_assert(sizeof(symbol)==sizeof(f->n),"POSIX function pointer size"); memcpy(&f->n,&symbol,sizeof(symbol)); } while(0);
    FUNCTIONS(LOAD)
#undef LOAD
    if(!f->InstantiateCoSimulation || !f->FreeInstance || !f->EnterInitializationMode || !f->ExitInitializationMode ||
       !f->GetFloat64 || !f->SetFloat64 || !f->DoStep || !f->Terminate ||
       (f->event_mode && (!f->EnterEventMode || !f->UpdateDiscreteStates || !f->EnterStepMode)) ||
       (f->state_support && (!f->GetFMUState || !f->SetFMUState || !f->FreeFMUState))) {
        fail(f,rc,"FMI binary missing required declared function");goto done;
    }
    f->adapter=(tempo_adapter_t){TEMPO_V2_INIT(tempo_adapter_t),.name="fmi3-cs",
        .capabilities={TEMPO_V2_INIT(tempo_capabilities_v2_t),.resolution=1,
            .features=TEMPO_FEATURE_VARIABLE_STEP|TEMPO_FEATURE_CONSTANT_INPUT|TEMPO_FEATURE_PRE_EVENT|TEMPO_FEATURE_EARLY_RETURN|TEMPO_FEATURE_BOUNDARY_EVENTS},
        .initialize=initialize,.advance=advance,.boundary=boundary,.destroy=destroy};
    if(f->event_mode) { f->adapter.capabilities.features|=TEMPO_FEATURE_EVENT;f->adapter.event=react; }
    if(f->cfg.replay_safe) {
        f->adapter.capabilities.features|=TEMPO_FEATURE_STAGED_EFFECTS|TEMPO_FEATURE_REPLAYABLE;
        if(f->state_support) { f->adapter.capabilities.features|=TEMPO_FEATURE_RESTORE_COMPLETE;
            f->adapter.save_state=save;f->adapter.restore_state=restore;f->adapter.release_state=release; }
    }
    rc=TEMPO_OK;
done: free(version);free(identifier);xmlFreeDoc(doc);return rc;
}
int tempo_fmi_open(const tempo_fmi_config_t *cfg,tempo_fmi_t **out,char *error,size_t capacity)
{
    if(!out) return TEMPO_ERR_INVALID_ARG;
    *out=NULL;
    if(!cfg || cfg->abi_version!=TEMPO_ABI_V2 || cfg->struct_size!=sizeof(*cfg) || !cfg->directory || cfg->directory[0]!='/' ||
        cfg->replay_safe>1 || !cfg->max_event_iterations || cfg->checkpoint_budget<sizeof(snapshot) || cfg->checkpoint_budget>SIZE_MAX ||
        !isfinite(cfg->time_tolerance_ns) || cfg->time_tolerance_ns<=0 || cfg->time_tolerance_ns>=0.5) {
        if(error && capacity) snprintf(error,capacity,"invalid FMI profile configuration");
        return TEMPO_ERR_INVALID_ARG;
    }
    tempo_fmi_t *f=calloc(1,sizeof(*f));if(!f) return TEMPO_ERR_NO_MEMORY;
    f->cfg=*cfg;f->directory=strdup(cfg->directory);
    int rc=f->directory?load_description(f):TEMPO_ERR_NO_MEMORY;
    if(rc<0) {if(error && capacity)snprintf(error,capacity,"%s",f->error);tempo_fmi_free(f);return rc;}
    *out=f;if(error && capacity)*error=0;return TEMPO_OK;
}
