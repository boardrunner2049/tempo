#ifndef TEMPO_COMPOSITION_H
#define TEMPO_COMPOSITION_H
#include "tempo/state.h"
#ifdef __cplusplus
extern "C" {
#endif
/* Parent-local port -> child participant/local port. Maps are copied. */
typedef struct tempo_boundary_map {
    uint32_t parent_port, child_participant, child_port;
} tempo_boundary_map_t;
typedef struct tempo_composite_config {
    uint32_t abi_version, struct_size;
    const tempo_boundary_map_t *inputs, *outputs;
    uint32_t n_inputs, n_outputs;
    uint32_t max_progress_calls, _reserved;
} tempo_composite_config_t;
/* Bind a sampled numerical composite, owning an already started child runtime
 * on success only. Both runtime plans remain caller-owned and must outlive all
 * runtimes. Child is initially at start and unattached; parent is not started.
 * Every parent port must map; outputs map once, inputs may fan out to unique
 * unconnected child inputs. Types/capacities and common time base are checked.
 * The child director actually executes; no graph flattening or direct leaf
 * calls. Maximum configured director depth is 64. The finite call budget
 * diagnoses a child that cannot reach a grant. Exact boundary event mapping
 * is not supplied by this profile; it must not be used as an event adapter.
 * Child runtime access after transfer is borrowed inspection only. */
TEMPO_API int tempo_composite_bind(tempo_runtime_t *parent,uint32_t participant,
                                  tempo_runtime_t *child,const tempo_composite_config_t *);
/* Registered-event composite with a local event director. Each input maps once;
 * each output aliases one child output. Boundary aliases preserve tags and
 * identity; only modeled connections add delay. Child autonomous events and
 * exported effects are visible immediately to enclosing event selection.
 * Leaf names must be globally unique for stable flat/nested semantic ordering.
 * Initial work must be timers/injected events, not initialize-time emissions.
 * Complete restoration requires all child state, staged effects and director
 * checkpoints. A parent scope then covers the whole event tree.
 * Ownership and depth rules match tempo_composite_bind. */
TEMPO_API int tempo_event_composite_bind(tempo_runtime_t *,uint32_t,tempo_runtime_t *,const tempo_composite_config_t *);
/* Hybrid child director with transparent exact input maps and candidate
 * output maps. All boundary inputs in this profile are exact; sampled input
 * boundaries require a separate compatible numerical composition. The child
 * must implement complete staged restoration and delegated hybrid reactions.
 * Continuous progress stops before the earliest child event; the enclosing
 * hybrid director coordinates its reaction. Ownership/depth rules above apply. */
TEMPO_API int tempo_hybrid_composite_bind(tempo_runtime_t *,uint32_t,tempo_runtime_t *,const tempo_composite_config_t *);
/* Mixed hybrid boundary: input_kinds has cfg->n_inputs entries, one per map,
 * each explicitly EVENT or SAMPLED. The array is copied on success. A sampled
 * map requires constant-input support at its target, preserves sample origin,
 * and holds the parent's interval estimate through child substeps. Connected
 * and nested boundary kinds must agree; no implicit event/sample conversion.
 * Unconnected sampled inputs need an explicit held value before advance.
 * All other ownership, restoration and depth rules match the hybrid binding.
 * Existing tempo_hybrid_composite_bind retains its all-exact contract. */
TEMPO_API int tempo_hybrid_composite_bind_mixed(tempo_runtime_t *,uint32_t,
    tempo_runtime_t *,const tempo_composite_config_t *,const tempo_communication_kind_t *input_kinds);
/* Bind an unconnected sampled input at an idle boundary. Payload is copied.
 * Explicit provenance describes the constant estimate's source and interval;
 * its sample tag may be an endpoint estimate. Never use for exact events.
 * Rejects compiled writers, wrong types/limits and nonconstant approximations. */
TEMPO_API int tempo_runtime_bind_sample(tempo_runtime_t *,uint32_t participant,
                                       uint32_t input,const tempo_payload_t *,
                                       const tempo_sample_provenance_t *);
/* Receive an existing exact occurrence into a restorable runtime scope.
 * For an owned event hierarchy, enter through the root boundary. Input aliases
 * route to a leaf ledger; all enclosing scopes wait for a tree rewind. Direct
 * receipt through a borrowed child handle returns ERR_STATE.
 * Only destination/local port are remapped; identity, tags and semantic order
 * are retained. Payload is copied into an ingress ledger outside snapshots.
 * receiver_epoch identifies the destination run (the origin epoch is retained).
 * Returns OK, COORD_DUPLICATE, COORD_STALE, or a negative error. After a new
 * receipt, forward execution waits until a scope rewind incorporates it.
 * Rewind must precede all new input in semantic order. Only open local scopes
 * support this service; it is not unbounded live ingress or Time Warp.
 * Provisional positive inputs are rejected until cancellation is supported.
 * Caller supplies stable semantic keys from a common configured identity
 * space; key collisions are errors, not network-arrival tie breaks. */
TEMPO_API int tempo_runtime_receive(tempo_runtime_t *,uint64_t receiver_epoch,
                                   uint32_t participant,uint32_t input,const tempo_message_t *);
TEMPO_API uint64_t tempo_runtime_epoch(const tempo_runtime_t *);
TEMPO_API bool tempo_runtime_pending_ingress(const tempo_runtime_t *);
#ifdef __cplusplus
}
#endif
#endif
