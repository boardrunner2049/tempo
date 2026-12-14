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
 * must outlive token. Release after success, rejection or failure. Speculative
 * policies use speculation.h tokens to authorize LP suffix restoration while
 * preserving committed clocks and acquired receipt knowledge. */
TEMPO_API int tempo_participant_save(tempo_runtime_t *, uint32_t, tempo_checkpoint_t **);
TEMPO_API int tempo_participant_restore(tempo_runtime_t *, const tempo_checkpoint_t *);
TEMPO_API void tempo_checkpoint_release(tempo_checkpoint_t *);
/* A provisional enclosing scope covers a complete local runtime: all model
 * state, director state, pending queue, clocks and logical counters. Restorable
 * composites recursively cover their children. Event exports must remain inside
 * the enclosing tree scope; mixed provisional/irrevocable boundaries are rejected. Routed
 * ingress uses a retained ledger outside snapshots (see composition.h). Transport identities and
 * diagnostics are not rewound. Owner runtime must outlive the scope token.
 * Begin only at an idle policy boundary. Scopes nest to depth 64. Accept and
 * discard require the top token. Rewind may target an ancestor: it invalidates
 * all younger scope tokens, then restores that ancestor. Accept releases its
 * token; rewind retains its target token;
 * discard restores then releases on success (on failure token remains owned).
 * Reset/free release remaining tokens.
 * Local event/numerical acceptances remain provisional while a scope exists.
 * Committed-event accessors expose only the prefix preceding the outer scope.
 * Periodic and conservative coordination snapshots are currently unsupported.
 * This is enclosing trial restoration, not a Time Warp cancellation protocol. */
typedef struct tempo_scope tempo_scope_t;
TEMPO_API int tempo_scope_begin(tempo_runtime_t *, tempo_scope_t **);
TEMPO_API int tempo_scope_rewind(tempo_scope_t *);
TEMPO_API int tempo_scope_accept(tempo_scope_t *);
TEMPO_API int tempo_scope_discard(tempo_scope_t *);
#ifdef __cplusplus
}
#endif
#endif
