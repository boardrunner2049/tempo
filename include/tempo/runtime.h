#ifndef TEMPO_RUNTIME_H
#define TEMPO_RUNTIME_H
#include "tempo/policy.h"
#ifdef __cplusplus
extern "C" {
#endif

typedef struct tempo_runtime_config {
    uint32_t abi_version, struct_size;
    tempo_time_t start, end; /* Half-open [start,end); state may reach end. */
    uint32_t work_budget, max_microsteps, max_payload, max_pending;
    uint32_t diagnostic_capacity, _reserved;
} tempo_runtime_config_t;

typedef enum tempo_observation_kind {
    TEMPO_OBS_EVENT = 1, TEMPO_OBS_REQUEST, TEMPO_OBS_GRANT, TEMPO_OBS_REACHED,
    TEMPO_OBS_CHECKPOINT, TEMPO_OBS_RESTORE, TEMPO_OBS_RELEASE,
    TEMPO_OBS_TRIAL, TEMPO_OBS_ACCEPT, TEMPO_OBS_REJECT, TEMPO_OBS_COMMIT,
    TEMPO_OBS_ROLLBACK, TEMPO_OBS_CANCEL, TEMPO_OBS_GVT, TEMPO_OBS_FAILURE
} tempo_observation_kind_t;
typedef struct tempo_observation {
    tempo_observation_kind_t kind;
    uint32_t participant;
    tempo_tag_t tag;
    uint64_t instance, trial;
    double value;
} tempo_observation_t;
typedef struct tempo_runtime_stats {
    uint64_t events, advances, grants, checkpoints, restores, releases;
    uint64_t diagnostic_dropped, pending_peak, state_bytes, state_peak;
    uint64_t iterations, retries, accepted_steps, rejected_steps;
    uint64_t rollbacks, cancellations, committed;
} tempo_runtime_stats_t;

/* The plan is borrowed and immutable through runtime_free. Config is copied.
 * policy and adapters are descriptors copied by the runtime. A legacy plan
 * may be inspected but legacy communication is rejected by v2 policies.
 * Call bind for every participant, then start. Error state is terminal until
 * a successful reset; free always works, including partial setup. */
TEMPO_API tempo_runtime_t *tempo_runtime_new(const tempo_plan_t *, const tempo_runtime_config_t *);
TEMPO_API void tempo_runtime_free(tempo_runtime_t *);
TEMPO_API int tempo_runtime_bind(tempo_runtime_t *, uint32_t, const tempo_adapter_t *, void *self);
TEMPO_API int tempo_runtime_start(tempo_runtime_t *, const tempo_policy_t *, const void *configuration);
TEMPO_API int tempo_runtime_progress(tempo_runtime_t *);
TEMPO_API int tempo_runtime_run(tempo_runtime_t *); /* Returns WAITING unchanged. */
TEMPO_API int tempo_runtime_reset(tempo_runtime_t *);
TEMPO_API const char *tempo_runtime_error(const tempo_runtime_t *);
TEMPO_API int tempo_runtime_fail(tempo_runtime_t *, int status, const char *message);
TEMPO_API const tempo_plan_t *tempo_runtime_plan(const tempo_runtime_t *);
TEMPO_API tempo_runtime_config_t tempo_runtime_configuration(const tempo_runtime_t *);
TEMPO_API int tempo_runtime_capabilities(const tempo_runtime_t *, uint32_t, tempo_capabilities_v2_t *);
TEMPO_API int tempo_runtime_clocks(const tempo_runtime_t *, uint32_t, tempo_progress_state_t *);
TEMPO_API int tempo_runtime_value(const tempo_runtime_t *, uint32_t, tempo_port_dir_t, uint32_t, tempo_payload_t *);

/* External ingress is closed at start for the complete-registration event
 * profile. Injected occurrences are retained for reset/replay. Runtime owns
 * the copied bytes. No inference from equal payloads, type or slot changes. */
TEMPO_API int tempo_runtime_inject(tempo_runtime_t *, uint32_t destination,
                                  uint32_t input, tempo_tag_t, const tempo_payload_t *);
/* Service for a public event policy: peek returns a borrowed record until
 * next queue mutation. Dispatch executes exactly one least-key event, applies
 * its input and records accepted effects. COMPLETE means none before end. */
TEMPO_API const tempo_message_t *tempo_runtime_peek(const tempo_runtime_t *);
TEMPO_API int tempo_runtime_dispatch(tempo_runtime_t *);
TEMPO_API void tempo_runtime_observe(tempo_runtime_t *, const tempo_observation_t *);
TEMPO_API const tempo_observation_t *tempo_runtime_observations(const tempo_runtime_t *, size_t *count);
TEMPO_API tempo_runtime_stats_t tempo_runtime_statistics(const tempo_runtime_t *);
/* Accepted event records, ordered by semantic dispatch order. Borrowed until
 * mutation/reset/free. They own payload copies independently of input slots.
 * Optimistic policies must withhold these records until commitment. */
TEMPO_API const tempo_message_t *tempo_runtime_committed_event(const tempo_runtime_t *, size_t index);
TEMPO_API size_t tempo_runtime_committed_count(const tempo_runtime_t *);
#ifdef __cplusplus
}
#endif
#endif
