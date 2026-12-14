#ifndef TEMPO_POLICY_H
#define TEMPO_POLICY_H
#include "tempo/adapter.h"
#include "tempo/federation.h"
#ifdef __cplusplus
extern "C" {
#endif

typedef struct tempo_runtime tempo_runtime_t;
typedef enum tempo_progress {
    TEMPO_PROGRESSED = 0, TEMPO_WAITING = 1, TEMPO_COMPLETE = 2
} tempo_progress_t; /* Errors are negative tempo_status values. */

typedef struct tempo_policy_requirements {
    uint32_t abi_version, struct_size;
    uint64_t participant_features;
    uint32_t communication_kinds; /* (1 << TEMPO_COMM_*) */
    uint32_t _reserved;
} tempo_policy_requirements_t;

/* Configuration is copied by create if retained. create failure must leave
 * *state NULL or a destroyable object; runtime calls destroy on partial state.
 * progress performs at most budget atomic operations; WAITING is not success
 * or deadlock. reset is invoked only after runtime/adapter reset succeeds.
 * Policies must use public runtime services, never private adapter state. */
typedef struct tempo_policy {
    uint32_t abi_version, struct_size;
    const char *name;
    int (*describe_requirements)(const void *, tempo_policy_requirements_t *);
    int (*validate)(tempo_runtime_t *, const void *);
    int (*create)(tempo_runtime_t *, const void *, void **state);
    int (*progress)(void *state, uint32_t budget);
    int (*reset)(void *state);
    void (*destroy)(void *state);
    /* Optional complete director state at an idle boundary. All three or none.
     * save returns an owned token (including immutable configuration references
     * valid for this policy lifetime); release frees it exactly once. Restore
     * follows runtime trial cleanup and must release any current private views.
     * It must not reset/reexecute adapters. No callback may publish effects. */
    int (*save_state)(void *state, void **token, size_t *bytes);
    int (*restore_state)(void *state, const void *token);
    void (*release_state)(void *state, void *token);
} tempo_policy_t;

TEMPO_API const tempo_policy_t *tempo_event_policy(void);
struct tempo_bound_provider;
typedef struct tempo_conservative_config {
    uint32_t abi_version, struct_size;
    tempo_time_t window; /* Execution limit, never a modeled delay. */
    uint32_t stall_limit, _reserved;
    const struct tempo_bound_provider *provider; /* NULL selects native contracts. */
} tempo_conservative_config_t;
TEMPO_API const tempo_policy_t *tempo_conservative_policy(void);
#ifdef __cplusplus
}
#endif
#endif
