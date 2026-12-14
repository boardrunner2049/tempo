#ifndef TEMPO_RESULTS_H
#define TEMPO_RESULTS_H
#include "tempo/runtime.h"
#ifdef __cplusplus
extern "C" {
#endif
/* Runtime-owned committed model outcome, distinct from infrastructure errors.
 * Message is copied, size bytes plus a convenience trailing NUL. Borrowed until
 * reset/free. Records are released in semantic event order, only at commitment. */
typedef struct tempo_model_result {
    uint32_t abi_version,struct_size;
    tempo_model_result_kind_t kind;
    int32_t code;
    uint32_t participant,size;
    tempo_semantic_key_t order;
    uint64_t cause,trial;
    const char *message;
} tempo_model_result_t;
/* Public policy opt-in during validate/create. Initial profile: native event
 * leaves only, without hierarchy, numerical trials or process transport.
 * Event reference and Time Warp call this service. Unsupported policies reject
 * MODEL_RESULTS before forward execution, rather than silently ignoring reports. */
TEMPO_API int tempo_runtime_enable_results(tempo_runtime_t *);
TEMPO_API size_t tempo_runtime_result_count(const tempo_runtime_t *);
TEMPO_API const tempo_model_result_t *tempo_runtime_result(const tempo_runtime_t *,size_t);
#ifdef __cplusplus
}
#endif
#endif
