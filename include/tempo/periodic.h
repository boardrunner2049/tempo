#ifndef TEMPO_PERIODIC_H
#define TEMPO_PERIODIC_H
#include "tempo/runtime.h"
#ifdef __cplusplus
extern "C" {
#endif

typedef struct tempo_activation {
    uint32_t participant, _reserved;
    tempo_time_t period, phase;
} tempo_activation_t;
typedef enum tempo_sample_phase {
    /* Freeze outputs before ANY reactions at the physical activation time.
     * All simultaneous ticks use that generation, then hold to their next tick.
     * Exact events use separate ports/reactions and are never held as samples. */
    TEMPO_SAMPLE_BEFORE_INSTANT = 1
} tempo_sample_phase_t;
typedef struct tempo_periodic_config {
    uint32_t abi_version, struct_size;
    const tempo_activation_t *activations;
    uint32_t count;
    tempo_sample_phase_t sample_phase;
} tempo_periodic_config_t;

/* Checked phase + index * period, no floating accumulation. Rejects zero
 * period, phase >= period, infinity and arithmetic overflow. */
TEMPO_API int tempo_activation_time(tempo_time_t period, tempo_time_t phase,
                                   uint64_t index, tempo_time_t *time);
/* Install bounded, lazy autonomous tick registration during policy setup.
 * Copies config/activation array. One queued tick per active participant.
 * Participants must expose all autonomous work through registered events or
 * these activations. Sampled inputs require constant holding, zero physical
 * delay and an activated destination. Exact-event inputs require EVENT.
 * Reset restarts tick indices; initialization itself is not an activation. */
TEMPO_API int tempo_runtime_enable_periodic(tempo_runtime_t *, const tempo_periodic_config_t *);
TEMPO_API const tempo_policy_t *tempo_periodic_policy(void);
#ifdef __cplusplus
}
#endif
#endif
