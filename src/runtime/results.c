#include "runtime_internal.h"
size_t tempo__result_bytes(const tempo_model_result_t *m) { return m?sizeof(*m)+(size_t)m->size+1:0; }
tempo_model_result_t *tempo__result_copy(const tempo_model_result_t *m)
{
    tempo_model_result_t *copy=malloc(tempo__result_bytes(m)); if(!copy) return NULL;
    *copy=*m; copy->message=(const char *)(copy+1); memcpy((char *)copy->message,m->message,(size_t)m->size+1); return copy;
}
int tempo_runtime_enable_results(tempo_runtime_t *r)
{
    if(!r || r->in_callback || r->trial || r->scope) return TEMPO_ERR_STATE;
    if(r->failure) return r->failure;
    bool needed=false;
    for(uint32_t i=0;i<r->plan->n_parts;i++) if(r->parts[i].caps.features&TEMPO_FEATURE_MODEL_RESULTS) {
        tempo_runtime_part_t *p=&r->parts[i]; needed=true;
        if(!p->initialized || !(p->caps.features&TEMPO_FEATURE_EVENT) || p->adapter.advance || p->event_child ||
            r->composition_parent || r->n_event_directors || r->hybrid || r->periodic || r->coordinated)
            return tempo__runtime_fail(r,TEMPO_ERR_UNSUPPORTED,"participant '%s': MODEL_RESULTS requires a native event-leaf result policy",p->ctx.name);
    }
    if(needed) r->results_enabled=true;
    return TEMPO_OK;
}
int tempo__result_report(const tempo_adapter_context_t *ctx,tempo_model_result_kind_t kind,int32_t code,const char *message,uint32_t size)
{
    tempo_runtime_t *r=ctx->host;
    if(!r || !r->in_callback || r->active!=ctx->participant_id || ctx!=&r->parts[r->active].ctx) return TEMPO_ERR_STATE;
    if(r->failure) return r->failure;
    if(!r->reacting || !r->results_enabled || !(r->parts[r->active].caps.features&TEMPO_FEATURE_MODEL_RESULTS))
        return tempo__runtime_fail(r,TEMPO_ERR_UNSUPPORTED,"participant '%s': model report outside supported MODEL_RESULTS event callback",ctx->name);
    if(r->callback_result) return tempo__runtime_fail(r,TEMPO_ERR_DUPLICATE,"participant '%s': duplicate terminal model result",ctx->name);
    if((kind!=TEMPO_MODEL_ASSERTION && kind!=TEMPO_MODEL_FINISHED) || (kind==TEMPO_MODEL_ASSERTION?code<=0:code!=0))
        return tempo__runtime_fail(r,TEMPO_ERR_INVALID_ARG,"participant '%s': invalid model result kind/code",ctx->name);
    if((uint64_t)size+sizeof(tempo_model_result_t)+1>SIZE_MAX || size>r->cfg.max_payload || (size && !message)) return tempo__runtime_fail(r,TEMPO_ERR_OVERFLOW,"participant '%s': model result text exceeds payload limit or is missing",ctx->name);
    if(size && memchr(message,0,size)) return tempo__runtime_fail(r,TEMPO_ERR_INVALID_ARG,"participant '%s': embedded NUL in model result",ctx->name);
    tempo_model_result_t *m=malloc(sizeof(*m)+(size_t)size+1); if(!m) return tempo__runtime_fail(r,TEMPO_ERR_NO_MEMORY,"cannot allocate model result");
    *m=(tempo_model_result_t){TEMPO_V2_INIT(tempo_model_result_t),.kind=kind,.code=code,.participant=r->active,.size=size,
        .order=r->callback_order,.cause=r->cause,.trial=tempo__execution_serial(r->executing),.message=(const char *)(m+1)};
    if(size) memcpy((char *)m->message,message,size);
    ((char *)m->message)[size]=0; r->callback_result=m;
    tempo_observation_t o={.kind=kind==TEMPO_MODEL_ASSERTION?TEMPO_OBS_MODEL_ASSERTION:TEMPO_OBS_MODEL_FINISHED,
        .participant=r->active,.tag=r->callback_tag,.instance=r->cause,.trial=m->trial,.value=code};
    tempo_runtime_observe(r,&o); return TEMPO_OK;
}
int tempo__results_reserve(tempo_runtime_t *r,uint32_t count)
{
    if(count>UINT32_MAX-r->n_results) return TEMPO_ERR_OVERFLOW;
    return TEMPO_RESERVE(&r->results,&r->cap_results,r->n_results+count,tempo_model_result_t *);
}
/* Consumes owned m; caller reserves capacity before any publication. */
int tempo__result_publish(tempo_runtime_t *r,tempo_model_result_t *m)
{
    r->results[r->n_results++]=m;
    if(m->kind==TEMPO_MODEL_ASSERTION)
        return tempo__runtime_fail(r,TEMPO_ERR_PARTICIPANT,"committed model assertion %d in '%s' at %llu:%u: %s",
            m->code,r->parts[m->participant].ctx.name,(unsigned long long)m->order.tag.time,m->order.tag.microstep,m->message);
    return TEMPO_OK;
}
void tempo__results_clear(tempo_runtime_t *r)
{
    free(r->callback_result); r->callback_result=NULL;
    for(uint32_t i=0;i<r->n_results;i++) free(r->results[i]);
    free(r->results); r->results=NULL; r->n_results=r->cap_results=0;
}
size_t tempo_runtime_result_count(const tempo_runtime_t *r) { return r?r->n_results:0; }
const tempo_model_result_t *tempo_runtime_result(const tempo_runtime_t *r,size_t i) { return r && i<r->n_results?r->results[i]:NULL; }
