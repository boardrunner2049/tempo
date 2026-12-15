#ifndef TEMPO_WORKER_SESSION_H
#define TEMPO_WORKER_SESSION_H
#include "tempo/worker_wire.h"
#ifdef __cplusplus
extern "C" {
#endif
/* Preconfigured native leaf session, reliable ordered stream profiles 2/3.
 * The caller provisions a matching compiled plan and unstarted worker before connecting;
 * no remote code loading or Python execution. Successful new owns both worker
 * and peer; failure leaves both with caller. Neither may be used independently.
 * All incoming commands must be from the configured authoritative endpoint.
 * New emits REGISTER(participant ID, profile=2 or 3) then offered CAPABILITIES.
 * INITIALIZE carries configured start/end ns (two big-endian u64 values).
 * EVENT carries an identified safe event. TIME_GRANT answers the worker's
 * outstanding TIME_REQUEST. SHUTDOWN is an empty orderly-close command.
 * Commands have nonzero request IDs; event IDs increase in their own namespace.
 * READY and SHUTDOWN replies have empty payloads. READY completes initialize or
 * event, REACHED completes advance. OUTPUT_BATCH and intrinsic BOUND_UPDATE
 * always precede the corresponding completion. Coverage counts original worker
 * frames, including control, not broker-hop sequence numbers.
 * This profile withholds KNOWN_ACTIVITY (no prediction message yet), and rejects
 * numerical execution. Profile 3 uses TW_EVENT and native checkpoint/commit
 * RPCs; see transport/README.md. Reset uses a fresh session/epoch.
 */
typedef struct tempo_worker_session_config {
    uint32_t abi_version,struct_size;
    uint32_t worker,authority,max_payload,max_receipts;
    uint64_t epoch,max_receipt_bytes;
} tempo_worker_session_config_t;
typedef struct tempo_worker_session tempo_worker_session_t;
TEMPO_API tempo_worker_session_t *tempo_worker_session_new(tempo_worker_t *,tempo_wire_peer_t *,const tempo_worker_session_config_t *);
TEMPO_API void tempo_worker_session_free(tempo_worker_session_t *);
/* Each unit flushes at most byte_budget bytes and receives at most byte_budget
 * bytes, or queues one response. At most one model execution callback and its
 * read-only bound query per unit. Callbacks
 * remain atomic under their adapter contract. WAITING never means completion.
 * Caller owns endpoint watchdog/process reaping; EOF before SHUTDOWN is failure.
 * COMPLETE means orderly session closure, not proof of simulation quiescence.
 * Protocol failures enqueue a bounded FAILURE diagnostic and drain it before
 * returning the error when the stream remains usable; IO failure is immediate.
 * No further model callbacks execute after failure. */
TEMPO_API int tempo_worker_session_progress(tempo_worker_session_t *,uint32_t work_budget,size_t byte_budget);
/* Exact duplicate commands are ignored, never reexecuted; reliable delivery
 * retains the original response. Conflicting duplicates fail. Receipts have
 * explicit count/byte budgets; exhaustion fails rather than losing dedup data.
 * Retire only after independent transport proof no new command <=sequence can
 * arrive at this worker. A higher command alone is NOT that proof. */
TEMPO_API int tempo_worker_session_retire(tempo_worker_session_t *,uint64_t sequence);
/* Native blocking convenience loop for a preconfigured endpoint. No Python
 * callback/poll loop is needed. work/byte budgets retain progress fairness.
 * idle_timeout_ms (1..3600000) is a wall-clock failure watchdog only; it never
 * advances simulation time. Returns COMPLETE on orderly shutdown or a sticky
 * error naming the endpoint. Caller retains destruction/process ownership. */
TEMPO_API int tempo_worker_session_run(tempo_worker_session_t *,uint32_t work_budget,size_t byte_budget,uint32_t idle_timeout_ms);
TEMPO_API const char *tempo_worker_session_error(const tempo_worker_session_t *);
#ifdef __cplusplus
}
#endif
#endif
