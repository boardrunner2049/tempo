/* Shared native adapter: event reference, public history and Time Warp. */
typedef struct { const tempo_adapter_context_t *ctx; int kind,x,saved,released; } model;
static int init(void *self,const tempo_adapter_context_t *ctx,tempo_capabilities_v2_t *caps)
{ ((model *)self)->ctx=ctx; return TEMPO_OK; }
static int event(void *self,const tempo_message_t *m)
{
    model *p=self; int value=(int)m->value.scalar.i64;
    if(p->kind==0 && value) { p->x=value; return TEMPO_OK; }
    p->x=p->kind==0?p->x+1:value;
    if(p->kind==2) return TEMPO_OK;
    tempo_payload_t output={.type=TEMPO_TYPE_INT64,.scalar.i64=p->x*(p->kind==1?2:1)};
    return tempo_emit(p->ctx,0,m->receive,&output);
}
static int save(void *self,void **token,size_t *bytes)
{ model *p=self; int *x=malloc(sizeof(*x)); if(!x) return TEMPO_ERR_NO_MEMORY; *x=p->x; *token=x; *bytes=sizeof(*x); p->saved++; return TEMPO_OK; }
static int model_reset(void *self) { ((model *)self)->x=0; return TEMPO_OK; }
static int restore(void *self,const void *token) { ((model *)self)->x=*(const int *)token; return TEMPO_OK; }
static void release(void *self,void *token) { ((model *)self)->released++; free(token); }
static tempo_adapter_t adapter={TEMPO_V2_INIT(tempo_adapter_t),.name="cascade",
    .capabilities={TEMPO_V2_INIT(tempo_capabilities_v2_t),.resolution=1,.features=TEMPO_FEATURE_EVENT|TEMPO_FEATURE_REGISTERED_WORK|TEMPO_FEATURE_RESTORE_COMPLETE|TEMPO_FEATURE_REPLAYABLE|TEMPO_FEATURE_STAGED_EFFECTS|TEMPO_FEATURE_RESET},
    .initialize=init,.event=event,.reset=model_reset,.save_state=save,.restore_state=restore,.release_state=release};
static tempo_plan_t *rollback_plan(const char *policy_name)
{
    tempo_federation_spec_t *s=tempo_spec_new(); OK(tempo_spec_set_policy(s,policy_name)); OK(tempo_spec_set_end_time(s,20));
    const char *names[]={"B","C","D"};
    for(unsigned i=0;i<3;i++) { uint32_t id; OK(tempo_spec_add_participant(s,names[i],"fixture",&id));
        OK(tempo_spec_add_port(s,id,"in",TEMPO_PORT_INPUT,TEMPO_TYPE_INT64,0,NULL));
        OK(tempo_spec_add_port(s,id,"out",TEMPO_PORT_OUTPUT,TEMPO_TYPE_INT64,0,NULL)); }
    tempo_connection_config_t link={TEMPO_V2_INIT(tempo_connection_config_t),.kind=TEMPO_COMM_EVENT,.delay=1};
    OK(tempo_spec_connect(s,"B.out","C.in",&link,NULL)); OK(tempo_spec_connect(s,"C.out","D.in",&link,NULL));
    tempo_plan_t *p=tempo_compile(s,NULL); CHECK(p); tempo_spec_free(s); return p;
}
