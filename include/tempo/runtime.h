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
    TEMPO_OBS_ROLLBACK, TEMPO_OBS_CANCEL, TEMPO_OBS_GVT, TEMPO_OBS_FAILURE,
    TEMPO_OBS_ERROR_ESTIMATE, TEMPO_OBS_PROVISIONAL_ACCEPT, TEMPO_OBS_ACTIVATION, TEMPO_OBS_BOUNDARY,
    TEMPO_OBS_MODEL_ASSERTION, TEMPO_OBS_MODEL_FINISHED,
    TEMPO_OBS_CHANNEL_BOUND, TEMPO_OBS_GRANT_CHANNEL, TEMPO_OBS_GRANT_INPUT,
    TEMPO_OBS_GRANT_ACTIVITY, TEMPO_OBS_GRANT_LIMIT, TEMPO_OBS_STOP
} tempo_observation_kind_t;
/* Diagnostic field meanings (all IDs refer to this runtime's compiled plan):
 * CHANNEL_BOUND: participant=destination, trial=connection, instance=covered
 *   producer sequence, tag=effective receive bound, value=phase (-1 if unknown).
 * GRANT_CHANNEL: participant=requester, instance=request ID, trial=connection,
 *   tag/value=the effective bound/phase considered for this request.
 * GRANT_INPUT: instance=request ID, trial=pending message instance, tag=receive.
 * GRANT_ACTIVITY/LIMIT: instance=request ID, tag=local activity/execution ceiling.
 * GRANT and REACHED: instance=request ID, value=authorized/reported phase.
 * STOP: instance=request ID, tag=reached, value=reported stop reason.
 * New kinds are additive; the record layout and existing kind numbers are
 * unchanged. Epoch is tempo_runtime_epoch(); reset clears diagnostic history.
 * Dependencies can be recorded for a request returning WAITING without a grant.
 * Records never authorize progress and may be dropped by the diagnostic budget. */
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
    uint64_t error_estimates, error_rejections, provisional_accepts;
    uint64_t activations;
} tempo_runtime_stats_t;

/* The plan is borrowed and immutable through runtime_free. Config is copied.
 * policy and adapters are descriptors copied by the runtime. A legacy plan
 * may be inspected but legacy communication is rejected by v2 policies.
 * Call bind for every participant, then start. Error state is terminal until
 * a successful reset; free always works, including partial setup. */
TEMPO_API tempo_runtime_t *tempo_runtime_new(const tempo_plan_t *, const tempo_runtime_config_t *);
/* Select the run identity before initialization or any injected work. An
 * unchanged epoch is harmless. Changing it after queued work is rejected;
 * configure each separately constructed child runtime before starting it too.
 * Remote session resets require a fresh runtime/session with a fresh epoch. */
TEMPO_API int tempo_runtime_set_epoch(tempo_runtime_t *,uint64_t epoch);
TEMPO_API uint64_t tempo_runtime_epoch(const tempo_runtime_t *);
TEMPO_API void tempo_runtime_free(tempo_runtime_t *);
TEMPO_API int tempo_runtime_bind(tempo_runtime_t *, uint32_t, const tempo_adapter_t *, void *self);
TEMPO_API int tempo_runtime_start(tempo_runtime_t *, const tempo_policy_t *, const void *configuration);
TEMPO_API int tempo_runtime_progress(tempo_runtime_t *);
/* Explicit bounded work for a containing director; same lifecycle/result rules. */
TEMPO_API int tempo_runtime_progress_budget(tempo_runtime_t *,uint32_t budget);
TEMPO_API int tempo_runtime_run(tempo_runtime_t *); /* Returns WAITING unchanged. */
TEMPO_API int tempo_runtime_reset(tempo_runtime_t *);
/* Enclosing-director ceiling, independent of configured end. Initially end.
 * Only [start, limit) events execute; continuous state can reach (limit,0).
 * Set between progress calls, with no active trial/callback/outstanding grant.
 * A ceiling cannot precede any reached/committed state. Raising it resumes the
 * existing director/queue; it does not reset participants. Reset retains it.
 * Invalid changes leave the old ceiling intact. All policies must honor the
 * ceiling through public dispatch/grant/trial services and return WAITING at
 * a temporary limit, reserving COMPLETE for the configured end/finished model.
 * This is a local execution authorization, never a channel lookahead promise. */
TEMPO_API int tempo_runtime_set_limit(tempo_runtime_t *, tempo_time_t limit);
TEMPO_API tempo_time_t tempo_runtime_limit(const tempo_runtime_t *);
/* True only when all continuous state is ready and no queued work strictly
 * before the ceiling remains. Registered event-only clocks need not advance.
 * False during a trial/callback/outstanding grant. Does not imply run end. */
TEMPO_API bool tempo_runtime_at_limit(const tempo_runtime_t *);
TEMPO_API const char *tempo_runtime_error(const tempo_runtime_t *);
TEMPO_API int tempo_runtime_fail(tempo_runtime_t *, int status, const char *message);
TEMPO_API const tempo_plan_t *tempo_runtime_plan(const tempo_runtime_t *);
TEMPO_API tempo_runtime_config_t tempo_runtime_configuration(const tempo_runtime_t *);
TEMPO_API int tempo_runtime_capabilities(const tempo_runtime_t *, uint32_t, tempo_capabilities_v2_t *);
/* Read the semantic ordering identity assigned to a local participant. Inspect
 * after the enclosing root is started: hierarchy assembly can reassign IDs.
 * IDs of routing/director wrappers do not represent leaf reactions. */
TEMPO_API int tempo_runtime_semantic_id(const tempo_runtime_t *, uint32_t, uint32_t *);
TEMPO_API int tempo_runtime_clocks(const tempo_runtime_t *, uint32_t, tempo_progress_state_t *);
TEMPO_API int tempo_runtime_value(const tempo_runtime_t *, uint32_t, tempo_port_dir_t, uint32_t, tempo_payload_t *);

/* Replaceable intrinsic bound discovery, separate from synchronization.
 * The provider context is borrowed until runtime_free. Results obey the
 * adapter output_bound contract, not an unconditional guess about channels.
 * The default provider invokes native adapter contracts/fallback reached time.
 * Enable during policy validation/create, after adapters are initialized. */
typedef struct tempo_bound_provider {
    uint32_t abi_version, struct_size;
    const char *name;
    void *context;
    int (*production)(void *context, tempo_runtime_t *, uint32_t, tempo_bound_t *);
} tempo_bound_provider_t;
/* Autonomous production bound, with pending descendant work included for a
 * registered composite. Opaque/advancing composites return known=0 unless a
 * supported external bound derivation exists. This is not a progress request;
 * the coordinator also incorporates queued inputs and channel dependencies. */
TEMPO_API int tempo_runtime_activity_bound(tempo_runtime_t *, uint32_t, tempo_bound_t *);
TEMPO_API int tempo_runtime_next_activity(tempo_runtime_t *, uint32_t, tempo_tag_t *);
TEMPO_API int tempo_runtime_enable_coordination(tempo_runtime_t *, const tempo_bound_provider_t *);
TEMPO_API int tempo_runtime_refresh_bounds(tempo_runtime_t *);
TEMPO_API int tempo_runtime_connection_bound(tempo_runtime_t *, uint32_t, tempo_bound_t *);
TEMPO_API int tempo_runtime_request(tempo_runtime_t *, uint32_t, const tempo_time_request_t *);
/* Compute and record a safe grant for the current request. WAITING means no
 * positive interval can be authorized. An issued grant cannot be replaced
 * until advance reports its result; request IDs prevent stale completion. */
TEMPO_API int tempo_runtime_grant(tempo_runtime_t *, uint32_t, tempo_time_grant_t *);
TEMPO_API int tempo_runtime_advance(tempo_runtime_t *, uint32_t,
                                   const tempo_time_grant_t *, tempo_step_result_t *);
/* COMPLETE recognizes a policy-reported completed run. During conservative
 * execution it also establishes that every advancing participant reached end/finished and no
 * relevant event remains; WAITING means unfinished work, never success. */
TEMPO_API int tempo_runtime_completion(tempo_runtime_t *);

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
 * Enclosing scopes withhold their provisional suffix until acceptance.
 * Optimistic policies must withhold these records until commitment. */
TEMPO_API const tempo_message_t *tempo_runtime_committed_event(const tempo_runtime_t *, size_t index);
TEMPO_API size_t tempo_runtime_committed_count(const tempo_runtime_t *);
/* Latest executed reaction, including provisional scope work. Borrowed until
 * the next mutation. NULL before any reaction or after restoring before it.
 * For director coordination/diagnostics only, never an irreversible sink. */
TEMPO_API const tempo_message_t *tempo_runtime_last_execution_event(const tempo_runtime_t *);
#ifdef __cplusplus
}
#endif
#endif
