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

/* Reliable producer-stream accounting. These return OK, DUPLICATE, STALE,
 * or a negative error. Sequence zero is reserved. Receipt is recorded only
 * AFTER the corresponding effect has been registered by the authority.
 * The bounded receive window permits data/control to use different routes.
 * A stream must outlive every channel referencing it. */
#define TEMPO_COORD_DUPLICATE 3
#define TEMPO_COORD_STALE 4
typedef struct tempo_stream tempo_stream_t;
typedef struct tempo_channel tempo_channel_t;
TEMPO_API tempo_stream_t *tempo_stream_new(uint64_t epoch, uint32_t origin, uint32_t window);
TEMPO_API void tempo_stream_free(tempo_stream_t *);
TEMPO_API int tempo_stream_seen(const tempo_stream_t *, uint64_t epoch, uint64_t sequence);
TEMPO_API int tempo_stream_receive(tempo_stream_t *, uint64_t epoch, uint64_t sequence);
TEMPO_API uint64_t tempo_stream_prefix(const tempo_stream_t *);
TEMPO_API tempo_channel_t *tempo_channel_new(tempo_stream_t *, uint32_t connection);
TEMPO_API void tempo_channel_free(tempo_channel_t *);
TEMPO_API int tempo_channel_offer(tempo_channel_t *, const tempo_bound_t *);
TEMPO_API int tempo_channel_effective(tempo_channel_t *, tempo_bound_t *);
TEMPO_API int tempo_channel_validate(const tempo_channel_t *, uint64_t epoch,
                                      uint64_t origin_sequence, tempo_tag_t receive);
TEMPO_API const char *tempo_channel_error(const tempo_channel_t *);

/* True only if the promise excludes another arrival at tag. */
TEMPO_API bool tempo_bound_closes(const tempo_bound_t *bound, tempo_tag_t tag);
#ifdef __cplusplus
}
#endif
#endif
