#ifndef TEMPO_WORKER_WIRE_H
#define TEMPO_WORKER_WIRE_H
#include "tempo/wire.h"
#include "tempo/worker.h"
#define TEMPO_WIRE_EFFECT_HEADER_SIZE 56u
#define TEMPO_WIRE_EFFECT_BATCH_HEADER_SIZE 8u
#ifdef __cplusplus
extern "C" {
#endif
/* OUTPUT_BATCH contains captured adapter operations, never routed events or
 * raw slot arrays. Profile 2 also carries explicit VALUE snapshots for candidate
 * output slots; these never create event occurrences. Count zero is a valid empty operation result. Envelope
 * request_id identifies a nonzero session operation. Operation order survives
 * encode/decode; equal payloads are retained. Payloads are copied on pack.
 * No physical delay, microstep, event identity or cause is added by this codec.
 * Those are assigned once by authority runtime registration of EMIT/TIMER.
 * Limit includes all batch headers/bytes and must not exceed MAX_PAYLOAD. */
TEMPO_API int tempo_wire_pack_effects(const tempo_wire_message_t *,const tempo_worker_effect_t *const *effects,
                                     uint32_t count,uint32_t limit,tempo_wire_frame_t **);
/* Fully validate the entire batch before exposing any record. The returned
 * handle owns a bounded offset index and BORROWS the immutable frame. Frame
 * must outlive handle and all returned views. No partial successful decode;
 * on error *out=NULL, including count/resource limit errors. Caller frees the
 * handle; individual records contain borrowed bytes, never owned pointers. */
typedef struct tempo_wire_effects tempo_wire_effects_t;
TEMPO_API int tempo_wire_unpack_effects(const tempo_wire_frame_t *,uint32_t max_effects,tempo_wire_effects_t **);
TEMPO_API uint32_t tempo_wire_effects_count(const tempo_wire_effects_t *);
TEMPO_API int tempo_wire_effect_at(const tempo_wire_effects_t *,uint32_t,tempo_worker_effect_t *);
TEMPO_API void tempo_wire_effects_free(tempo_wire_effects_t *);
#ifdef __cplusplus
}
#endif
#endif
