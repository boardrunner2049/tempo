#ifndef TEMPO_PROCESS_H
#define TEMPO_PROCESS_H
#include "tempo/runtime.h"
#include "tempo/wire.h"
#ifdef __cplusplus
extern "C" {
#endif
/* Authoritative native bridge for preconfigured worker-session profile 2.
 * One broker stream multiplexes workers. The borrowed runtime owns every model
 * clock, connection, queue and safe grant. Remote adapters only execute those
 * operations; this bridge does not implement a second scheduling algorithm.
 * Use the event/conservative policy with compatible leaf capabilities.
 * Numerical, optimistic, remote composite and in-place reset are unavailable.
 * Create before injected work when selecting a non-default epoch. Success owns
 * peer, failure leaves it with caller. Add mappings, bind, then runtime_start.
 * Coordinator must outlive the runtime: runtime_free first, coordinator_free
 * second. The owner launches/reaps worker/broker processes and supplies a
 * matching plan to workers; this API does not launch external executables. */
typedef struct tempo_process_config {
    uint32_t abi_version,struct_size;
    uint32_t authority,max_workers,max_payload,max_effects;
    uint32_t receive_window,max_receipts,io_budget,timeout_ms;
    uint64_t epoch,max_receipt_bytes;
} tempo_process_config_t;
typedef struct tempo_process tempo_process_t;
TEMPO_API tempo_process_t *tempo_process_new(tempo_runtime_t *,tempo_wire_peer_t *,const tempo_process_config_t *);
TEMPO_API void tempo_process_free(tempo_process_t *);
TEMPO_API int tempo_process_add_worker(tempo_process_t *,uint32_t participant,uint32_t endpoint);
/* Collect REGISTER/offered CAPABILITIES and bind reusable proxy adapters through
 * public runtime operations. initialize obtains actual capabilities and routes
 * initialization effects before policy validation. Partial failure is terminal;
 * runtime_free releases each successful binding exactly once. */
TEMPO_API int tempo_process_bind(tempo_process_t *);
/* Normal close requires runtime completion and fully accounted callback results.
 * Shut down workers and await their replies, then send SHUTDOWN to brokers in
 * caller-provided child-before-parent order. No broker completion is inferred
 * from queue emptiness. Owner waits/reaps processes after this returns.
 * On failed/aborted runs, free closes the authority stream; owner must terminate
 * and reap any processes which do not exit after the diagnosed disconnect. */
TEMPO_API int tempo_process_close(tempo_process_t *,const uint32_t *brokers,uint32_t count);
TEMPO_API const char *tempo_process_error(const tempo_process_t *);
/* Adapter callbacks wait natively with a finite wall-clock deadline while
 * pumping traffic from ALL workers. No Python callback or simulated-time
 * advancement during IO waits. Runtime callbacks remain atomic model operations.
 * Transport request IDs and runtime request IDs are separately correlated; an
 * ungranted runtime request need not consume a worker request ID. */
#ifdef __cplusplus
}
#endif
#endif
