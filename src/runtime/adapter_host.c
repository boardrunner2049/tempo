#include "adapter_host.h"
static tempo_adapter_host_t *host(const tempo_adapter_context_t *ctx)
{
    if (!ctx || ctx->abi_version!=TEMPO_ABI_V2 || ctx->struct_size!=sizeof(*ctx)) return NULL;
    return ctx->host;
}
int tempo_emit(const tempo_adapter_context_t *ctx,uint32_t port,tempo_tag_t tag,const tempo_payload_t *value)
{
    tempo_adapter_host_t *h=host(ctx);
    return h && h->emit ? h->emit(ctx,port,tag,value):TEMPO_ERR_STATE;
}
int tempo_schedule_at(const tempo_adapter_context_t *ctx,uint32_t port,tempo_tag_t production,tempo_tag_t receive,const tempo_payload_t *value)
{
    tempo_adapter_host_t *h=host(ctx);
    return h && h->schedule ? h->schedule(ctx,port,&production,receive,value):TEMPO_ERR_STATE;
}
int tempo_schedule(const tempo_adapter_context_t *ctx,uint32_t port,tempo_tag_t receive,const tempo_payload_t *value)
{
    tempo_adapter_host_t *h=host(ctx);
    return h && h->schedule ? h->schedule(ctx,port,NULL,receive,value):TEMPO_ERR_STATE;
}

int tempo_report_result(const tempo_adapter_context_t *ctx,tempo_model_result_kind_t kind,int32_t code,const char *message,uint32_t size)
{
    tempo_adapter_host_t *h=host(ctx);
    return h && h->result?h->result(ctx,kind,code,message,size):TEMPO_ERR_UNSUPPORTED;
}
