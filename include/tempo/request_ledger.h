#ifndef TEMPO_REQUEST_LEDGER_H
#define TEMPO_REQUEST_LEDGER_H
#include "tempo/wire_records.h"
#include "tempo/worker_wire.h"
#ifdef __cplusplus
extern "C" {
#endif
/* Authority-side protocol bookkeeping for one already admitted worker stream.
 * It never selects a grant, advances a model clock, routes an effect or infers
 * a bound. The coordinator must use runtime coordination for those operations.
 * One request may execute at a time. All frames use the configured origin,
 * source, destination and epoch. This operation-stream profile starts at 1
 * and has dedicated TIME_REQUEST/EVENT/OUTPUT_BATCH/REACHED operations.
 * The session validates admission/control frames before account(). Sequence
 * includes data AND control frames. */
typedef struct tempo_request_ledger_config {
    uint32_t abi_version, struct_size;
    uint32_t worker, authority, receive_window, max_records;
    uint64_t epoch, max_bytes;
} tempo_request_ledger_config_t;
typedef struct tempo_request_ledger tempo_request_ledger_t;
TEMPO_API tempo_request_ledger_t *tempo_request_ledger_new(const tempo_request_ledger_config_t *);
TEMPO_API void tempo_request_ledger_free(tempo_request_ledger_t *);
/* Session admission/control integration: probe checks origin/epoch and exact
 * duplicate identity without acknowledging a new frame. Account retains and
 * acknowledges a frame AFTER caller validates its session state/payload and
 * registers any non-advance effects. TIME_REQUEST and REACHED must use their
 * dedicated operations. Advance outputs must use prepare+registered instead.
 * The caller must not use account as a grant or bound validation substitute. */
TEMPO_API int tempo_request_ledger_probe(tempo_request_ledger_t *,const tempo_wire_frame_t *);
TEMPO_API int tempo_request_ledger_account(tempo_request_ledger_t *,const tempo_wire_frame_t *);
/* Frames are borrowed for the call and copied for exact duplicate/conflict
 * checking. Return OK, COORD_DUPLICATE, COORD_STALE, or a negative sticky
 * failure. Old epochs/requests never complete newer work; future epochs fail.
 * Request IDs must increase after accepted completion, without wraparound. */
TEMPO_API int tempo_request_ledger_request(tempo_request_ledger_t *,const tempo_wire_frame_t *);
/* Pending/authorize return WAITING until the request prefix is registered. */
TEMPO_API int tempo_request_ledger_pending(const tempo_request_ledger_t *,tempo_time_request_t *);
/* Record a grant already validated by the runtime, with its starting tag.
 * Repeated identical authorization is idempotent. No replacement/withdrawal
 * of an issued grant. Provisional grants require an unsupported protocol. */
TEMPO_API int tempo_request_ledger_authorize(tempo_request_ledger_t *,tempo_tag_t start,const tempo_time_grant_t *);
/* Two-phase effect receipt: prepare validates/copies before caller registers
 * the occurrence with the runtime. Returned event bytes borrow ledger storage
 * until retirement/reset/free. Register only AFTER successful runtime routing.
 * Registration allocates nothing. A prepared duplicate not yet registered
 * returns OK so a caller can retry registration, never false acknowledgement. */
TEMPO_API int tempo_request_ledger_prepare_effect(tempo_request_ledger_t *,const tempo_wire_frame_t *,tempo_message_t *);
/* Native worker OUTPUT_BATCH variant. Fully validates all records and their
 * grant/production range before returning a borrowed view over retained bytes.
 * Caller owns/frees the view before retiring/resetting/freeing this ledger.
 * Register the frame only after ALL operations have been routed, in order.
 * A partial routing failure must abort or retain caller-side continuation;
 * retrying the whole batch after partially publishing it duplicates effects. */
TEMPO_API int tempo_request_ledger_prepare_outputs(tempo_request_ledger_t *,const tempo_wire_frame_t *,
                                                  uint32_t max_effects,tempo_wire_effects_t **);
TEMPO_API int tempo_request_ledger_registered(tempo_request_ledger_t *,uint64_t sequence);
/* REACHED must cover the complete original frame prefix preceding itself
 * (covered_sequence == sequence-1). It may arrive before data on another path.
 * Ready returns WAITING until all covered frames are validated/registered.
 * Accept only after the coordinator validates/applies the result to its runtime.
 * A subsequent request is not admitted before this explicit acceptance. */
TEMPO_API int tempo_request_ledger_reached(tempo_request_ledger_t *,const tempo_wire_frame_t *);
TEMPO_API int tempo_request_ledger_ready(const tempo_request_ledger_t *,tempo_step_result_t *);
TEMPO_API int tempo_request_ledger_accept(tempo_request_ledger_t *,uint64_t request_id);
TEMPO_API uint64_t tempo_request_ledger_prefix(const tempo_request_ledger_t *);
/* Reclaim exact frame copies only when transport retirement independently
 * proves no new occurrence at/below prefix can appear. Prefix must already be
 * received. Retired duplicates are ignored; request/grant/result correlation
 * and latest effect production tag survive retirement. No automatic eviction
 * to satisfy a memory budget. Exhaustion is an explicit resource failure. */
TEMPO_API int tempo_request_ledger_retire(tempo_request_ledger_t *,uint64_t prefix);
/* Abort/reset protocol epoch, strictly increasing. Does NOT reset workers or
 * runtime state: caller must do both before admitting the new run. */
TEMPO_API int tempo_request_ledger_reset(tempo_request_ledger_t *,uint64_t epoch);
TEMPO_API const char *tempo_request_ledger_error(const tempo_request_ledger_t *);
#ifdef __cplusplus
}
#endif
#endif
