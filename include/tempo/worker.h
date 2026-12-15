#ifndef TEMPO_WORKER_H
#define TEMPO_WORKER_H
#include "tempo/runtime.h"
#ifdef __cplusplus
extern "C" {
#endif
/* Native callback executor for one leaf participant. It never selects grants
 * or routes effects. The authoritative runtime authorizes each operation.
 * No Python callbacks, policy loop or implicit lookahead. Speculative state is
 * allocated only by explicit enable_speculation before start.
 * A plan is borrowed through free; successful new transfers responsibility for destroy(self), if provided.
 * Failure leaves self with the caller. Start invokes initialize once, including
 * on failure. Destruction is safe after partial initialization. */
typedef struct tempo_worker_config {
    uint32_t abi_version,struct_size;
    uint32_t participant,max_effects,max_payload,_reserved;
    uint64_t max_effect_bytes;
    tempo_time_t start;
} tempo_worker_config_t;
typedef struct tempo_worker tempo_worker_t;
typedef enum tempo_worker_effect_kind {
    TEMPO_WORKER_EMIT=1, TEMPO_WORKER_TIMER=2, TEMPO_WORKER_VALUE=3
} tempo_worker_effect_kind_t;
/* A captured adapter operation, NOT a routed model event. The authority invokes
 * emit/schedule_at in the corresponding proxy callback, assigning identities,
 * causes, stable emission order, modeled delay and destinations exactly once.
 * EMIT.receive equals production (no connection has been applied yet).
 * Session profile 2 appends VALUE snapshots for candidate output slots; these
 * are not exact events and must never be passed to emit/schedule. VALUE tags
 * equal the completed callback boundary. Executor effect lists contain only
 * the explicit EMIT/TIMER operations; snapshots use worker_value below.
 * Returned records and payload bytes are borrowed until acknowledge/free. */
typedef struct tempo_worker_effect {
    tempo_worker_effect_kind_t kind;
    uint32_t port;
    tempo_tag_t production,receive;
    tempo_payload_t value;
} tempo_worker_effect_t;
TEMPO_API tempo_worker_t *tempo_worker_new(const tempo_plan_t *,const tempo_worker_config_t *,const tempo_adapter_t *,void *self);
TEMPO_API void tempo_worker_free(tempo_worker_t *);
/* Borrowed immutable plan; configuration is returned by value. */
TEMPO_API const tempo_plan_t *tempo_worker_plan(const tempo_worker_t *);
TEMPO_API tempo_worker_config_t tempo_worker_configuration(const tempo_worker_t *);
TEMPO_API int tempo_worker_start(tempo_worker_t *);
/* Opt-in event-only distributed Time Warp profile. Call before session/start.
 * Tokens and complete model/slot state stay in the worker process. These idle
 * operations never serialize opaque adapter pointers. IDs/receipt knowledge and
 * the committed frontier are never restored. All state is released on free. */
TEMPO_API int tempo_worker_enable_speculation(tempo_worker_t *,uint32_t max_records,uint64_t max_bytes);
TEMPO_API bool tempo_worker_is_speculative(const tempo_worker_t *);
TEMPO_API int tempo_worker_save(tempo_worker_t *,uint64_t *token,uint64_t *bytes);
TEMPO_API int tempo_worker_restore(tempo_worker_t *,uint64_t token);
TEMPO_API int tempo_worker_release(tempo_worker_t *,uint64_t token);
TEMPO_API int tempo_worker_commit(tempo_worker_t *,tempo_tag_t frontier,bool prepare);
/* Capabilities are projected to this profile: exact event/advance/bounds only.
 * Profile 3 additionally exposes complete event snapshots. Numerical
 * evaluation, periodic and composite operations are not
 * advertised, even if the underlying adapter implements them. Sampled routes
 * touching this participant are rejected. Complete registered work means every
 * autonomous timer has been returned to the authority before READY/REACHED. */
TEMPO_API int tempo_worker_capabilities(const tempo_worker_t *,tempo_capabilities_v2_t *);
TEMPO_API int tempo_worker_advance(tempo_worker_t *,const tempo_time_grant_t *,tempo_step_result_t *);
/* Caller supplies an authorized event in full LP semantic order (provisional
 * in profile 3, closed/safe otherwise). This
 * operation applies its input once and invokes one native event reaction.
 * An advancing participant must already be at the event's physical boundary.
 * Duplicate transport frames must be removed before invoking this operation. */
TEMPO_API int tempo_worker_event(tempo_worker_t *,const tempo_message_t *);
TEMPO_API int tempo_worker_output_bound(tempo_worker_t *,tempo_bound_t *);
TEMPO_API int tempo_worker_next_activity(tempo_worker_t *,tempo_tag_t *);
/* Borrow current candidate output bytes until the next callback/free. */
TEMPO_API int tempo_worker_value(const tempo_worker_t *,uint32_t output,tempo_payload_t *);
TEMPO_API tempo_tag_t tempo_worker_reached(const tempo_worker_t *);
TEMPO_API size_t tempo_worker_effect_count(const tempo_worker_t *);
TEMPO_API const tempo_worker_effect_t *tempo_worker_effect(const tempo_worker_t *,size_t);
/* Acknowledge ONLY after the entire operation's effects are registered or
 * durably owned by ordered transport. Until then, further execution is refused.
 * Failure is terminal; failed callback effects are never available to publish.
 * Free releases every captured payload even on failure; no implicit discard. */
TEMPO_API int tempo_worker_acknowledge(tempo_worker_t *);
TEMPO_API const char *tempo_worker_error(const tempo_worker_t *);
#ifdef __cplusplus
}
#endif
#endif
