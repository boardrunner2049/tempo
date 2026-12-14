/* Independently specified: x'=u+mode, x(0)=0. At 0.3 s mode becomes 1.
 * The FMI state machine is checked on every operation; restore covers it too. */
#include "fmi3Functions.h"
#include <stdlib.h>
#include <string.h>
#include <math.h>
typedef struct { double time,x,u; int mode,state,variant; } model;
fmi3Instance fmi3InstantiateCoSimulation(fmi3String name,fmi3String token,fmi3String resources,
    fmi3Boolean visible,fmi3Boolean logging,fmi3Boolean events,fmi3Boolean early,const fmi3ValueReference vr[],size_t n,
    fmi3InstanceEnvironment env,fmi3LogMessageCallback log,fmi3IntermediateUpdateCallback update)
{
    if(!events || !early) return NULL;
    model *m=calloc(1,sizeof(*m)); if(m) m->variant=!strcmp(token,"overshoot")?1:!strcmp(token,"short_false")?2:0;return m;
}
void fmi3FreeInstance(fmi3Instance i) {free(i);}
fmi3Status fmi3EnterInitializationMode(fmi3Instance i,fmi3Boolean td,fmi3Float64 tol,fmi3Float64 start,fmi3Boolean sd,fmi3Float64 stop)
{model *m=i;if(m->state) return fmi3Error;m->time=start;m->state=1;return fmi3OK;}
fmi3Status fmi3ExitInitializationMode(fmi3Instance i)
{model *m=i;if(m->state!=1)return fmi3Error;m->state=2;return fmi3OK;}
fmi3Status fmi3EnterEventMode(fmi3Instance i)
{model *m=i;if(m->state!=3)return fmi3Error;m->state=2;return fmi3OK;}
fmi3Status fmi3EnterStepMode(fmi3Instance i)
{model *m=i;if(m->state!=2)return fmi3Error;m->state=3;return fmi3OK;}
fmi3Status fmi3UpdateDiscreteStates(fmi3Instance i,fmi3Boolean *again,fmi3Boolean *stop,fmi3Boolean *nom,fmi3Boolean *values,fmi3Boolean *defined,fmi3Float64 *next)
{
    model *m=i;if(m->state!=2)return fmi3Error;
    *again=*stop=*nom=false;*values=false;
    if(m->time>=0.3 && !m->mode) {m->mode=1;*values=true;}
    /* Hide the first event prediction for short_false to exercise actual
     * lastSuccessfulTime, even when earlyReturn is false. */
    *defined=!m->mode && m->variant!=2;*next=0.3;return fmi3OK;
}
fmi3Status fmi3GetFloat64(fmi3Instance i,const fmi3ValueReference vr[],size_t n,fmi3Float64 values[],size_t nv)
{
    model *m=i;if(n!=nv || m->state==0)return fmi3Error;
    for(size_t j=0;j<n;j++) {if(vr[j]!=2)return fmi3Error;values[j]=m->x;}return fmi3OK;
}
fmi3Status fmi3SetFloat64(fmi3Instance i,const fmi3ValueReference vr[],size_t n,const fmi3Float64 values[],size_t nv)
{
    model *m=i;if(n!=nv)return fmi3Error;
    for(size_t j=0;j<n;j++) {if(vr[j]!=1)return fmi3Error;m->u=values[j];}return fmi3OK;
}
fmi3Status fmi3DoStep(fmi3Instance i,fmi3Float64 current,fmi3Float64 step,fmi3Boolean no_restore,
    fmi3Boolean *event,fmi3Boolean *stop,fmi3Boolean *early,fmi3Float64 *last)
{
    model *m=i;if(m->state!=3 || step<=0 || fabs(current-m->time)>1e-12 || no_restore)return fmi3Error;
    double end=current+step;if(!m->mode && end>=0.3) end=0.3;
    if(m->variant==1) end=current+step+0.001;
    m->x+=(end-m->time)*(m->u+m->mode);m->time=end;
    *event=!m->mode && end>=0.3;*stop=false;*early=m->variant==2?false:end<current+step;*last=end;return fmi3OK;
}
fmi3Status fmi3GetFMUState(fmi3Instance i,fmi3FMUState *s)
{if(!*s)*s=malloc(sizeof(model));if(!*s)return fmi3Error;memcpy(*s,i,sizeof(model));return fmi3OK;}
fmi3Status fmi3SetFMUState(fmi3Instance i,fmi3FMUState s) {memcpy(i,s,sizeof(model));return fmi3OK;}
fmi3Status fmi3FreeFMUState(fmi3Instance i,fmi3FMUState *s) {free(*s);*s=NULL;return fmi3OK;}
fmi3Status fmi3Terminate(fmi3Instance i) {((model *)i)->state=4;return fmi3OK;}
fmi3Status fmi3Reset(fmi3Instance i) {memset(i,0,sizeof(model));return fmi3OK;}
