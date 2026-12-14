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
TEMPO_API const tempo_policy_t *tempo_hybrid_policy(void);
#ifdef __cplusplus
}
#endif
#endif
