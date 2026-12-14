#ifndef TEMPO_BROKER_H
#define TEMPO_BROKER_H
#include "tempo/wire.h"
#ifdef __cplusplus
extern "C" {
#endif
/* Forwarding only: brokers never infer a safe grant or an event timestamp. */
typedef enum tempo_broker_peer_role {
    TEMPO_BROKER_PARENT=1, TEMPO_BROKER_CHILD=2,
    TEMPO_BROKER_WORKER=3, TEMPO_BROKER_COORDINATOR=4
} tempo_broker_peer_role_t;
typedef struct tempo_broker_config {
    uint32_t abi_version, struct_size;
    uint32_t id, authority, max_peers, max_routes;
    uint64_t epoch;
} tempo_broker_config_t;
typedef struct tempo_broker_stats {
    uint64_t received, forwarded, stale, shutdowns;
    uint64_t held_frames, peak_held_frames;
} tempo_broker_stats_t;
typedef struct tempo_broker tempo_broker_t;
TEMPO_API tempo_broker_t *tempo_broker_new(const tempo_broker_config_t *);
/* Destroys every successful peer binding, closing its owned fd. Safe after any
 * setup/progress failure. Descriptor/name ownership matches wire_peer_new. */
TEMPO_API void tempo_broker_free(tempo_broker_t *);
TEMPO_API int tempo_broker_add_peer(tempo_broker_t *,uint32_t endpoint,
    tempo_broker_peer_role_t,const tempo_wire_peer_config_t *,uint32_t *peer_index);
/* Compile stable destination IDs to a next-hop peer. At most one parent and
 * one coordinator are allowed; coordinator belongs only at a root. Parent is
 * the fallback for unknown destinations. Unknown root routes fail. A route
 * back to the incoming peer is an error, never an indefinitely circulating
 * frame. Worker/child upstream frames must address the authority; this profile
 * forbids local payload bypass. Every peer must have its own endpoint route declared explicitly. */
TEMPO_API int tempo_broker_add_route(tempo_broker_t *,uint32_t destination,uint32_t peer_index);
TEMPO_API int tempo_broker_start(tempo_broker_t *);
/* Each bounded unit flushes and receives at most one peer, rotating fairly.
 * byte_budget is per unit and direction. WAITING means socket/backpressure;
 * caller polls its owned descriptors. No blocking or automatic reconnect.
 * A full destination queue retains at most one complete input frame per peer;
 * further input from that peer pauses until the retained frame can be sent.
 * Older epochs are counted and discarded, future epochs fail. Other original
 * envelope/payload bytes remain unchanged, including duplicate controls.
 * Complete only after an empty SHUTDOWN from authority to this broker AND
 * all retained/outgoing frames drain. The authority must first establish run
 * quiescence; a broker cannot establish it from socket queues. Leaf EOF is
 * orderly only after its own shutdown was forwarded; unexpected EOF is fatal.
 * Infrastructure errors are sticky and name endpoint/routing operation. */
TEMPO_API int tempo_broker_progress(tempo_broker_t *,uint32_t units,size_t byte_budget);
TEMPO_API tempo_broker_stats_t tempo_broker_statistics(const tempo_broker_t *);
/* Native blocking convenience loop for a preconfigured endpoint. No Python
 * callback/poll loop is needed. work/byte budgets retain progress fairness.
 * idle_timeout_ms (1..3600000) is a wall-clock failure watchdog only; it never
 * advances simulation time. Returns COMPLETE on orderly shutdown or a sticky
 * error naming the endpoint. Caller retains destruction/process ownership. */
TEMPO_API int tempo_broker_run(tempo_broker_t *,uint32_t work_budget,size_t byte_budget,uint32_t idle_timeout_ms);
TEMPO_API const char *tempo_broker_error(const tempo_broker_t *);
#ifdef __cplusplus
}
#endif
#endif
