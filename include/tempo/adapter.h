#ifndef TEMPO_ADAPTER_H
#define TEMPO_ADAPTER_H
#include "tempo/coordination.h"
#ifdef __cplusplus
extern "C" {
#endif

#define TEMPO_FEATURE_MODEL_RESULTS     (UINT64_C(1) << 17)
#define TEMPO_FEATURE_EVENT_DIRECTOR    (UINT64_C(1) << 16)
#define TEMPO_FEATURE_EVENT             (UINT64_C(1) << 0)
#define TEMPO_FEATURE_REGISTERED_WORK   (UINT64_C(1) << 1)
#define TEMPO_FEATURE_PRE_EVENT         (UINT64_C(1) << 2)
#define TEMPO_FEATURE_VARIABLE_STEP     (UINT64_C(1) << 3)
#define TEMPO_FEATURE_CONSTANT_INPUT    (UINT64_C(1) << 4)
#define TEMPO_FEATURE_EARLY_RETURN      (UINT64_C(1) << 5)
#define TEMPO_FEATURE_EVALUATE          (UINT64_C(1) << 6)
#define TEMPO_FEATURE_RESTORE_COMPLETE  (UINT64_C(1) << 7)
#define TEMPO_FEATURE_SERIALIZE_STATE   (UINT64_C(1) << 8)
#define TEMPO_FEATURE_REPLAYABLE        (UINT64_C(1) << 9)
#define TEMPO_FEATURE_STAGED_EFFECTS    (UINT64_C(1) << 10)
#define TEMPO_FEATURE_RESET             (UINT64_C(1) << 11)
#define TEMPO_FEATURE_OUTPUT_BOUND      (UINT64_C(1) << 12)
#define TEMPO_FEATURE_BOUNDARY_EVENTS   (UINT64_C(1) << 15)
#define TEMPO_FEATURE_PERIODIC          (UINT64_C(1) << 14)
#define TEMPO_FEATURE_KNOWN_ACTIVITY    (UINT64_C(1) << 13)

typedef struct tempo_capabilities_v2 {
    uint32_t abi_version, struct_size;
    uint64_t features;
    tempo_time_t period, phase, resolution, fixed_step;
} tempo_capabilities_v2_t;

typedef struct tempo_adapter_context {
    uint32_t abi_version, struct_size;
    uint32_t participant_id, n_inputs, n_outputs, _reserved;
    const char *name;
    const tempo_port_desc_t *input_desc, *output_desc;
    const tempo_slot_t *inputs;
    tempo_slot_t *outputs; /* Candidate sampled values, never an event queue. */
    const tempo_sample_provenance_t *input_provenance;
    tempo_tag_t start;
    void *host; /* Opaque; use only with public services below. */
} tempo_adapter_context_t;

/* Copied at bind. Successful binding transfers responsibility for exactly one
 * destroy(self), including partial initialization. Callback contexts and plan
 * remain alive until runtime_free. No callback calls another adapter.
 * initialize may narrow advertised capabilities, never expand them.
 * event consumes one occurrence; no batching/zero-duration advance substitute.
 * evaluate changes only candidates/disposable caches, not clocks or events.
 * snapshot returns an adapter-owned token; release_state releases it once.
 * Complete restoration includes timers/modes/RNG/device state. Serialized
 * state is a distinct capability and is not inferred from snapshot support. */
typedef struct tempo_adapter {
    uint32_t abi_version, struct_size;
    const char *name;
    tempo_capabilities_v2_t capabilities;
    int (*initialize)(void *, const tempo_adapter_context_t *, tempo_capabilities_v2_t *actual);
    int (*event)(void *, const tempo_message_t *);
    /* Atomic periodic transition at the indicated tag, separate from init
     * and exact-event reaction. It may emit timestamped effects. */
    int (*activate)(void *, tempo_tag_t);
    int (*advance)(void *, const tempo_time_grant_t *, tempo_step_result_t *);
    int (*evaluate)(void *);
    /* Discover ALL autonomous activity due at this physical boundary. Do not
     * integrate, consume events, change discrete modes, or change outputs.
     * May register timestamped effects and update restorable registration
     * bookkeeping. Repeated calls must not duplicate unconsumed occurrences.
     * Input-triggered transitions occur through event, whose effects must also
     * be completely reported. The runtime rebinds sampled inputs before probing. */
    int (*boundary)(void *, tempo_tag_t);
    /* Intrinsic/autonomous production bound: earlier input-triggered effects
     * are accounted for separately by the runtime dependency graph. Include
     * delivered but unfinished local work. Unknown is known=0, not infinity.
     * A promise's closed phase excludes its exact tag, not all microsteps at
     * the same physical time. Callback must be side-effect-free. */
    int (*output_bound)(void *, tempo_bound_t *);
    /* A prediction can cap a desired deadline, but grants never treat it as
     * an output promise. NEVER means no currently known activity. */
    int (*next_activity)(void *, tempo_tag_t *);
    int (*save_state)(void *, void **token, size_t *bytes);
    int (*restore_state)(void *, const void *token);
    void (*release_state)(void *, void *token);
    int (*reset)(void *);
    void (*destroy)(void *);
    /* EVENT_DIRECTOR: expose the local director's least event without running
     * it. progress_event performs one bounded local unit and returns a borrowed
     * completed leaf record, or NULL for routing-only progress. Wrappers add no
     * reaction/microstep. Returned records remain valid until the next mutation. */
    const tempo_message_t *(*peek_event)(void *);
    int (*progress_event)(void *, const tempo_message_t **completed);
} tempo_adapter_t;

typedef enum tempo_model_result_kind {
    TEMPO_MODEL_ASSERTION = 1, TEMPO_MODEL_FINISHED = 2
} tempo_model_result_kind_t;
/* One terminal model outcome per native event callback, with MODEL_RESULTS.
 * ASSERTION code must be positive; FINISHED code must be zero. Copy size bytes
 * (at most runtime max_payload); missing bytes/embedded NUL/oversize fail.
 * Report last, then return TEMPO_OK. Emission or a second report afterward is a
 * contract error. Negative callback returns remain immediate runtime failures.
 * Speculative reports suspend this LP until rollback or commitment. FINISHED
 * means no further relevant input is permitted after commitment; earlier input
 * may undo it before commitment. An assertion aborts only when committed.
 * The function's OK means staged, never committed or successful simulation. */
TEMPO_API int tempo_report_result(const tempo_adapter_context_t *,tempo_model_result_kind_t,
                                 int32_t code,const char *message,uint32_t size);

/* Valid only during this participant's initialize/event/activate/advance/boundary callback.
 * Inputs must have the declared port type. Bytes are copied before return.
 * A failure must be returned by the callback; it also poisons the runtime so
 * an adapter cannot ignore an emission error and report a successful run. */
TEMPO_API int tempo_emit(const tempo_adapter_context_t *, uint32_t output,
                        tempo_tag_t production, const tempo_payload_t *);
/* Register autonomous work at a local input port. At initialization tag may
 * equal start; in a callback it must strictly follow the current cause tag. */
/* Explicit production tag for an event detected inside an advance. Production
 * must be inside the granted interval; receive must follow production (except
 * an initial autonomous event may equal the starting tag). No retimestamping
 * on restore: a detector must report the same logical occurrence on retry. */
TEMPO_API int tempo_schedule_at(const tempo_adapter_context_t *, uint32_t input,
                               tempo_tag_t production, tempo_tag_t receive, const tempo_payload_t *);
TEMPO_API int tempo_schedule(const tempo_adapter_context_t *, uint32_t input,
                            tempo_tag_t receive, const tempo_payload_t *);
#ifdef __cplusplus
}
#endif
#endif
