#ifndef TEMPO_STATE_H
#define TEMPO_STATE_H
#include "tempo/runtime.h"
#ifdef __cplusplus
extern "C" {
#endif

typedef struct tempo_checkpoint tempo_checkpoint_t;
/* Local participant snapshot: model token, clocks, input/output candidates,
 * provenance and logical counters. Does NOT include inbound queues, received
 * message knowledge, transport IDs or diagnostic observations. Owner runtime
 * must outlive token. Release after success, rejection or failure. */
TEMPO_API int tempo_participant_save(tempo_runtime_t *, uint32_t, tempo_checkpoint_t **);
TEMPO_API int tempo_participant_restore(tempo_runtime_t *, const tempo_checkpoint_t *);
TEMPO_API void tempo_checkpoint_release(tempo_checkpoint_t *);
#ifdef __cplusplus
}
#endif
#endif
