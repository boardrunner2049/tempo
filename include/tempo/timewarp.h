#ifndef TEMPO_TIMEWARP_H
#define TEMPO_TIMEWARP_H
#include "tempo/speculation.h"
#ifdef __cplusplus
extern "C" {
#endif
/* Deterministic local transport controls. First matching rule wins; a rule
 * matches source/destination (ANY wildcard), exact receive tag (NEVER wildcard),
 * and positive/negative kind. Delay counts dispatcher work turns, NOT simulated
 * time. All generated copies remain owned/accounted for until receipt. */
typedef struct tempo_timewarp_delay {
    uint32_t source,destination;
    tempo_tag_t receive;
    uint32_t negative,delay_turns;
} tempo_timewarp_delay_t;
typedef struct tempo_timewarp_stats {
    uint64_t turns,positive_frames,negative_frames,duplicates,cancellations;
    uint64_t anti_before_positive,retired,retained_bytes,peak_bytes;
    uint64_t forward_events,lead_pauses,history_pauses;
    tempo_tag_t gvt;
} tempo_timewarp_stats_t;
typedef struct tempo_timewarp_config {
    uint32_t abi_version,struct_size;
    uint32_t max_records,max_frames;
    uint64_t max_bytes;
    tempo_time_t max_lead;
    /* reverse_delivery alternates newest/oldest-ready turns for fairness. */
    uint32_t forward_batch,duplicate_positive,duplicate_negative,reverse_delivery;
    const uint32_t *order; uint32_t order_count;
    const tempo_timewarp_delay_t *delays; uint32_t delay_count;
    /* Optional caller-owned observation storage, borrowed until runtime_free.
     * It is overwritten at creation/reset and updated between atomic operations.
     * No callbacks, host clocks or Python operations occur in the policy loop. */
    tempo_timewarp_stats_t *statistics;
} tempo_timewarp_config_t;
/* One LP per registered event-only participant, one host process. All external
 * input must be injected before start; autonomous work must be fully registered.
 * Explicit native selection: plan policy="time_warp", then runtime_start with
 * this descriptor/configuration. Remote, continuous and mixed boundaries reject
 * missing restoration/replay capabilities. See docs/timewarp.md for frontier,
 * retirement and resource contracts. */
TEMPO_API const tempo_policy_t *tempo_timewarp_policy(void);
#ifdef __cplusplus
}
#endif
#endif
