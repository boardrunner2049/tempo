#ifndef TEMPO_COORDINATION_H
#define TEMPO_COORDINATION_H
#include "tempo/exchange.h"
#include "tempo/participant.h"
#ifdef __cplusplus
extern "C" {
#endif

typedef enum tempo_boundary_phase {
    TEMPO_PRE_EVENT = 0, TEMPO_CLOSED_BOUNDARY = 1
} tempo_boundary_phase_t;
/* known=0 is unknown, never infinity. An open promise excludes tags < tag;
 * a closed promise also excludes tag. Coverage is an origin-stream prefix. */
typedef struct tempo_bound {
    tempo_tag_t tag;
    uint64_t epoch, covered_sequence;
    uint32_t known;
    tempo_boundary_phase_t phase;
} tempo_bound_t;

typedef struct tempo_time_request {
    uint64_t request_id;
    tempo_tag_t desired;
} tempo_time_request_t;
typedef struct tempo_time_grant {
    uint64_t request_id;
    tempo_tag_t allowed;
    tempo_boundary_phase_t phase;
    uint32_t provisional;
} tempo_time_grant_t;
typedef struct tempo_step_result {
    uint64_t request_id;
    tempo_tag_t reached;
    tempo_boundary_phase_t phase;
    tempo_stop_reason_t reason;
} tempo_step_result_t;
typedef struct tempo_progress_state {
    tempo_time_request_t requested;
    tempo_time_grant_t granted;
    tempo_step_result_t reached;
    tempo_tag_t speculative, committed;
} tempo_progress_state_t;

/* True only if the promise excludes another arrival at tag. */
TEMPO_API bool tempo_bound_closes(const tempo_bound_t *bound, tempo_tag_t tag);
#ifdef __cplusplus
}
#endif
#endif
