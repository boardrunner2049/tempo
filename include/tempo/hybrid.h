#ifndef TEMPO_HYBRID_H
#define TEMPO_HYBRID_H
#include "tempo/numerical.h"
#ifdef __cplusplus
extern "C" {
#endif

typedef struct tempo_hybrid_config {
    uint32_t abi_version, struct_size;
    tempo_numerical_config_t numerical;
    uint32_t max_boundary_retries, _reserved;
} tempo_hybrid_config_t;
/* Whole-region restorable hybrid profile. Advancing participants require
 * variable/pre-event stepping and complete boundary-event discovery. Pure
 * event participants require complete registered work. All exact ingress is
 * closed/registered at start in this local profile. */
TEMPO_API int tempo_runtime_enable_hybrid(tempo_runtime_t *);
/* Bind current sampled boundary values, then discover this participant's due
 * autonomous events without integrating or applying discrete transitions.
 * Every participant must close discovery at a common physical boundary before
 * exact dispatch can finalize it. Exact reactions may reopen discovery. */
TEMPO_API int tempo_runtime_probe_boundary(tempo_runtime_t *, uint32_t participant);
/* Delegate exact reactions to an enclosing director. Configure once after
 * start and before progress; only the local hybrid profile supports this mode.
 * Continuous progress/discovery remains local. progress returns WAITING at a
 * discovered event boundary instead of consuming the occurrence. This is not a
 * conservative lookahead promise. Reset retains this execution configuration. */
TEMPO_API int tempo_runtime_delegate_events(tempo_runtime_t *);
TEMPO_API bool tempo_runtime_events_delegated(const tempo_runtime_t *);
/* Authorize the least pending occurrence at exactly boundary, after all local
 * participants have reached and closed discovery at its physical time. The
 * occurrence may be at the temporary execution ceiling, but must be strictly
 * before the configured run end. No clock/deadline is rewritten. Returns
 * PROGRESSED for one reaction, WAITING for incomplete discovery, or an error.
 * After reaction, use normal progress or probe each participant again before
 * authorizing further same-time reactions. Only delegated hybrid mode accepts
 * this operation. Failed validation leaves the occurrence pending. */
TEMPO_API int tempo_runtime_dispatch_boundary(tempo_runtime_t *, tempo_tag_t boundary);
TEMPO_API const tempo_policy_t *tempo_hybrid_policy(void);
#ifdef __cplusplus
}
#endif
#endif
