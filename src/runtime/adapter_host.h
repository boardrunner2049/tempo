#ifndef TEMPO_ADAPTER_HOST_INTERNAL_H
#define TEMPO_ADAPTER_HOST_INTERNAL_H
#include "tempo/adapter.h"
/* Opaque context host prefix. Both local runtimes and native workers provide
 * these services. No adapter may inspect it or call another adapter. */
typedef struct tempo_adapter_host {
    int (*emit)(const tempo_adapter_context_t *,uint32_t,tempo_tag_t,const tempo_payload_t *);
    int (*schedule)(const tempo_adapter_context_t *,uint32_t,const tempo_tag_t *,tempo_tag_t,const tempo_payload_t *);
    int (*result)(const tempo_adapter_context_t *,tempo_model_result_kind_t,int32_t,const char *,uint32_t);
} tempo_adapter_host_t;
int tempo__slots_new(const tempo_port_desc_t *,uint32_t,tempo_slot_t **,uint8_t **);
#endif
