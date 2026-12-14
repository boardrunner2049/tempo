#ifndef TEMPO_NUMERICAL_H
#define TEMPO_NUMERICAL_H
#include "tempo/state.h"
#ifdef __cplusplus
extern "C" {
#endif

typedef struct tempo_sample_view tempo_sample_view_t;
typedef struct tempo_trial tempo_trial_t;
/* Owned output generation, independent of subsequent model restoration.
 * All output types are copied, including byte payloads. Owner runtime must
 * outlive views. Refresh changes only the selected producer's entries.
 * Binding resolves sampled connections only; it preserves original sample
 * tags and records the intended constant-input interval. Delayed signals
 * require a history resolver and are rejected by this first profile. */
TEMPO_API int tempo_sample_view_capture(tempo_runtime_t *, tempo_sample_view_t **);
TEMPO_API int tempo_sample_view_refresh(tempo_sample_view_t *, uint32_t participant);
TEMPO_API int tempo_sample_view_bind(tempo_runtime_t *, const tempo_sample_view_t *,
                                    uint32_t participant, tempo_time_t start, tempo_time_t end);
TEMPO_API int tempo_sample_view_value(const tempo_sample_view_t *, uint32_t global_output,
                                     tempo_payload_t *, tempo_sample_provenance_t *);
TEMPO_API void tempo_sample_view_free(tempo_sample_view_t *);

/* One whole-runtime numerical region, complete restoration required.
 * No coordination grants/committed event dispatch while a trial is active.
 * begin saves every participant; rewind restores model, values and counters
 * and discards all trial effects. Views owned by policies survive rewind.
 * Advance is provisional and reports actual reached time. evaluate calls
 * the distinct algebraic operation, never advance(0), and forbids emission.
 * accept publishes only a complete smooth interval, then commits once.
 * discard restores the baseline and releases it, even after callback error.
 * Trials form a stack (maximum depth 64). Accepting a child retains its
 * state/effects provisionally in its parent; only outer acceptance commits.
 * Only the top trial can execute, rewind, accept or discard. A child boundary
 * cannot exceed its parent boundary. Native hierarchy deliveries are journaled
 * by enclosing trials; rewind removes only their identified queued occurrences.
 * Exact descendant reactions wait until ancestor intervals accept. Journal
 * retention is bounded by max_pending per trial and counted in state bytes.
 * Reset/free release the complete stack. */
TEMPO_API int tempo_trial_begin(tempo_runtime_t *, tempo_time_t end, tempo_trial_t **);
/* Borrowed current token, or NULL; reset invalidates owned trial tokens even
 * when a later adapter reset fails. Useful for policy cleanup after failure. */
TEMPO_API tempo_trial_t *tempo_runtime_trial(tempo_runtime_t *);
typedef struct tempo_effect_view tempo_effect_view_t;
/* Owned semantic effect copies survive restoration. Identity/trial/transport
 * instance fields are ignored by equality; logical keys, tags and bytes are
 * compared in deterministic semantic order. Release even on rejected trials. */
TEMPO_API int tempo_trial_effects_capture(const tempo_trial_t *, tempo_effect_view_t **);
TEMPO_API bool tempo_effect_view_equal(const tempo_effect_view_t *, const tempo_effect_view_t *);
TEMPO_API void tempo_effect_view_free(tempo_effect_view_t *);
/* Borrowed least trial boundary: staged effects, pending descendant work and
 * journaled deliveries (including targets outside this local director). NULL
 * if empty. effect_count counts staged and still-pending journaled effects. */
TEMPO_API const tempo_message_t *tempo_trial_pending_effect(const tempo_trial_t *);
TEMPO_API size_t tempo_trial_effect_count(const tempo_trial_t *);
/* Error-estimate records are independent of fixed-point iteration residuals. */
TEMPO_API int tempo_trial_error_estimate(tempo_trial_t *, double residual);
TEMPO_API int tempo_trial_residual(tempo_trial_t *, uint32_t iteration, double residual);
TEMPO_API int tempo_trial_rewind(tempo_trial_t *);
TEMPO_API int tempo_trial_advance(tempo_trial_t *, uint32_t, tempo_step_result_t *);
/* Advance only the logical readiness of a complete-registration event model
 * with no advance callback. No simulator time is invented for an opaque model. */
TEMPO_API int tempo_trial_idle(tempo_trial_t *, uint32_t);
TEMPO_API int tempo_trial_evaluate(tempo_trial_t *, uint32_t);
TEMPO_API int tempo_trial_accept(tempo_trial_t *);
TEMPO_API int tempo_trial_discard(tempo_trial_t *);

/* The first director covers the whole plan: zero-delay constant sampled
 * connections, floating coupling variables, explicit permutation order.
 * iterative=0 is a single sweep; iterative=1 restores before every retry.
 * algebraic=1 evaluates at the current time and requires iterative=1.
 * Scalar tolerances apply to every connected floating output; residuals
 * include each coupling variable once. Configuration/order are copied. */
typedef enum tempo_coupling {
    TEMPO_JACOBI = 0, TEMPO_GAUSS_SEIDEL = 1
} tempo_coupling_t;
typedef enum tempo_step_control {
    TEMPO_STEP_FIXED = 0, TEMPO_STEP_DOUBLING = 1
} tempo_step_control_t;
typedef struct tempo_numerical_config {
    uint32_t abi_version, struct_size;
    tempo_coupling_t coupling;
    uint32_t iterative, algebraic, max_iterations;
    tempo_time_t step;
    double absolute_tolerance, relative_tolerance;
    const uint32_t *order;
    uint32_t order_count, _reserved;
    tempo_step_control_t step_control;
    uint32_t max_retries;
    tempo_time_t min_step, max_step;
    double error_absolute_tolerance, error_relative_tolerance;
} tempo_numerical_config_t;
TEMPO_API const tempo_policy_t *tempo_numerical_policy(void);
#ifdef __cplusplus
}
#endif
#endif
