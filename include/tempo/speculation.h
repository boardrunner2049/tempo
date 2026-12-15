#ifndef TEMPO_SPECULATION_H
#define TEMPO_SPECULATION_H
#include "tempo/state.h"
#include "tempo/results.h"
#ifdef __cplusplus
extern "C" {
#endif
/* Local event-LP execution/history mechanism, not a synchronization algorithm.
 * Enable during policy creation. Requires registered, replayable, completely
 * restorable event leaves with staged effects. No advancing/composite or mixed
 * irrevocable regions. Remote leaves require an installed commitment protocol. Caller policy owns positive/negative receipt,
 * deduplication, transport and pending-input ledgers OUTSIDE these snapshots. */
typedef struct tempo_speculation_config {
    uint32_t abi_version, struct_size;
    uint32_t max_records, _reserved;
    uint64_t max_bytes;
} tempo_speculation_config_t;
/* Optional native distributed commitment protocol, copied before start.
 * The context is borrowed through runtime_free. Called between atomic callbacks
 * before publishing any newly committed result. It must establish quiescence,
 * register all covered effects and acknowledge the global decision at every
 * worker. Failure aborts without publishing this round's results. */
typedef struct tempo_commit_protocol {
    uint32_t abi_version,struct_size;
    void *context;
    int (*commit)(void *,tempo_tag_t);
} tempo_commit_protocol_t;
TEMPO_API int tempo_speculation_set_commit_protocol(tempo_runtime_t *,const tempo_commit_protocol_t *);
typedef struct tempo_execution tempo_execution_t;
typedef enum tempo_execution_state {
    TEMPO_EXECUTION_PROVISIONAL=0, TEMPO_EXECUTION_UNDONE=1, TEMPO_EXECUTION_COMMITTED=2
} tempo_execution_state_t;
/* Policy storage shares the configured budget: tighten the service limit before
 * execution after accounting separately owned transport/receipt bytes. This does
 * not reclaim or discard state. A limit below retained state is rejected. */
TEMPO_API int tempo_speculation_memory_limit(tempo_runtime_t *,uint64_t bytes);
/* Record one newly applied cancellation for common diagnostics/counters. The
 * policy owns deduplication; this does not itself undo a receiver. A newly
 * applied cancellation below the committed frontier is a fatal contract error. */
TEMPO_API int tempo_speculation_note_cancellation(tempo_runtime_t *,const tempo_message_t *);
TEMPO_API int tempo_speculation_enable(tempo_runtime_t *,const tempo_speculation_config_t *);
/* Transfer the least initial registered/injected event from the runtime queue.
 * OK owns *out; WAITING means no initial work. Release with message_release.
 * These inputs must enter the policy's retained ledger, not a rollback snapshot. */
TEMPO_API int tempo_speculation_take_initial(tempo_runtime_t *,tempo_message_t **out);
TEMPO_API void tempo_message_release(tempo_message_t *);
/* Copy one valid retained input and snapshot its participant before executing.
 * No input/output is published to the ordinary delivery queue or committed trace.
 * The returned runtime-owned token holds owned effects, valid until release/reset/
 * free. Policy must route EVERY effect through its own transport/receipt service.
 * Inputs must follow the LP's full semantic key; a straggler requires rollback.
 * Bounds include checkpoint, record and effect bytes. Exhaustion is an explicit
 * resource error; it never forces commitment. Callback/contract failure is fatal. */
TEMPO_API int tempo_speculation_execute(tempo_runtime_t *,const tempo_message_t *,tempo_execution_t **out);
/* Borrowed provisional model result, or NULL. Released with the execution. */
TEMPO_API const tempo_model_result_t *tempo_execution_result(const tempo_execution_t *);
TEMPO_API const tempo_message_t *tempo_execution_input(const tempo_execution_t *);
TEMPO_API size_t tempo_execution_effect_count(const tempo_execution_t *);
TEMPO_API const tempo_message_t *tempo_execution_effect(const tempo_execution_t *,size_t);
TEMPO_API tempo_execution_state_t tempo_execution_status(const tempo_execution_t *);
/* Undo the target and every later provisional event in that LP. Restores model,
 * slots, clocks and logical emission counters only. Tokens retain input/effect
 * identity for replay/cancellation. Caller MUST send anti-messages for each undone
 * transmission before forward work/commitment; this operation does not cancel a
 * receiver. Other LP state and newly received input knowledge are untouched. */
TEMPO_API int tempo_speculation_rollback(tempo_execution_t *);
/* Policy supplies a proven global frontier, accounting for ALL pending/held
 * positives, negatives, autonomous work and external ingress. Call between
 * callbacks after rollback/cancellation transitions finish. This service checks
 * monotonicity and initial work, but cannot prove the caller's private transport
 * accounting. Commit strictly below frontier, merge all LP records in semantic
 * order. Undone tokens must be released before commitment. Checkpoints for still
 * provisional events remain, even when their saved clock precedes frontier. */
TEMPO_API int tempo_speculation_commit(tempo_runtime_t *,tempo_tag_t frontier);
TEMPO_API tempo_tag_t tempo_speculation_frontier(const tempo_runtime_t *);
/* Release only UNDONE/COMMITTED tokens. PROVISIONAL returns ERR_STATE.
 * Runtime reset/free also releases all tokens and owned checkpoint resources. */
TEMPO_API int tempo_execution_release(tempo_execution_t *);
#ifdef __cplusplus
}
#endif
#endif
