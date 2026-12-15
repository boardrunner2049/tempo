#ifndef TEMPO_RUNTIME_INTERNAL_H
#define TEMPO_RUNTIME_INTERNAL_H
#include "tempo_internal.h"
#include "adapter_host.h"
#include "tempo/runtime.h"
#include "tempo/state.h"
#include "tempo/numerical.h"
#include "tempo/periodic.h"
#include "tempo/hybrid.h"
#include "tempo/composition.h"
#include "tempo/speculation.h"
typedef struct tempo_speculation tempo_speculation_t;
typedef struct tempo_periodic_state tempo_periodic_state_t;

typedef struct {
    tempo_runtime_t *target, *connection_owner;
    uint32_t destination, input, connection;
    tempo_time_t delay;
} tempo_event_route_t;

typedef struct tempo_runtime_part {
    tempo_adapter_t adapter;
    tempo_capabilities_v2_t caps;
    tempo_adapter_context_t ctx;
    void *self;
    tempo_runtime_t *event_child;
    const tempo_boundary_map_t *event_inputs;
    const tempo_communication_kind_t *event_input_kinds;
    uint32_t n_event_inputs;
    const tempo_boundary_map_t *event_outputs;
    uint32_t n_event_outputs;
    bool bound, initialized, permanent_finished, request_pending, grant_pending;
    uint32_t stable_id;
    uint64_t emission, commit_serial, origin_sequence;
    tempo_time_t boundary_ready;
    tempo_stream_t *stream;
    tempo_progress_state_t clocks;
    tempo_slot_t *inputs, *outputs;
    uint8_t *input_bytes, *output_bytes;
    tempo_sample_provenance_t *provenance;
} tempo_runtime_part_t;

struct tempo_runtime {
    tempo_adapter_host_t host;
    const tempo_plan_t *plan;
    tempo_runtime_t *composition_parent;
    uint32_t composition_height, n_event_directors;
    tempo_runtime_config_t cfg;
    tempo_time_t execution_limit, latest_reaction;
    tempo_semantic_key_t latest_semantic_key;
    bool has_semantic_key;
    tempo_runtime_part_t *parts;
    tempo_delivery_queue_t queue;
    tempo_policy_t policy;
    void *policy_state;
    bool started, initializing, finished, in_callback, policy_created, coordinated, advancing;
    tempo_bound_provider_t provider;
    tempo_bound_t *production_bounds;
    tempo_channel_t **channels;
    uint32_t active;
    tempo_tag_t callback_tag;
    uint64_t cause, external_sequence, epoch;
    int failure;
    char error[512];
    tempo_message_t **effects, **committed, **seeds;
    tempo_runtime_t **effect_targets, **effect_connection_owners;
    uint32_t cap_effect_connection_owners;
    uint32_t cap_effect_targets;
    uint32_t *event_route_offsets;
    tempo_event_route_t *event_routes;
    uint32_t n_event_routes, cap_event_routes;
    uint32_t n_effects, cap_effects, n_committed, cap_committed, n_seeds, cap_seeds;
    tempo_observation_t *observations;
    size_t n_observations;
    tempo_runtime_stats_t stats;
    tempo_checkpoint_t *checkpoints;
    tempo_scope_t *scope;
    tempo_speculation_t *speculation;
    tempo_commit_protocol_t commit_protocol;
    tempo_execution_t *executing;
    tempo_model_result_t *callback_result, **results;
    uint32_t n_results,cap_results;
    bool results_enabled, reacting;
    tempo_semantic_key_t callback_order;
    const tempo_checkpoint_t *speculation_restore;
    tempo_message_t **ingress;
    uint32_t n_ingress, cap_ingress;
    bool ingress_dirty;
    bool scope_restoring;
    tempo_trial_t *trial;
    tempo_periodic_state_t *periodic;
    bool evaluating, hybrid, initial_output_emitted;
    bool events_delegated, dispatching_boundary;
    uint64_t next_trial;
};

int tempo__result_report(const tempo_adapter_context_t *,tempo_model_result_kind_t,int32_t,const char *,uint32_t);
size_t tempo__result_bytes(const tempo_model_result_t *);
tempo_model_result_t *tempo__result_copy(const tempo_model_result_t *);
int tempo__results_reserve(tempo_runtime_t *,uint32_t);
int tempo__result_publish(tempo_runtime_t *,tempo_model_result_t *);
void tempo__results_clear(tempo_runtime_t *);
uint64_t tempo__execution_serial(const tempo_execution_t *);
int tempo__runtime_react(tempo_runtime_t *,tempo_message_t *);
int tempo__speculation_capture(tempo_runtime_t *);
void tempo__speculation_free(tempo_runtime_t *);
void tempo__runtime_host_init(tempo_runtime_t *);
tempo_message_t *tempo__message_copy(const tempo_message_t *);
bool tempo__payload_equal(const tempo_payload_t *, const tempo_payload_t *);
int tempo__hybrid_event_ready(tempo_runtime_t *, const tempo_message_t *, bool local);
int tempo__sample_view_hold(tempo_runtime_t *, const tempo_sample_view_t *, uint32_t, tempo_time_t, tempo_time_t);
int tempo__runtime_enqueue_activation(tempo_runtime_t *, uint32_t, tempo_time_t);
int tempo__periodic_before(tempo_runtime_t *, const tempo_message_t *);
int tempo__periodic_after(tempo_runtime_t *, const tempo_message_t *);
int tempo__periodic_reset(tempo_runtime_t *);
void tempo__periodic_free(tempo_runtime_t *);
uint64_t tempo__trial_id(const tempo_trial_t *);
int tempo__trial_route(tempo_runtime_t *, tempo_runtime_t *);
int tempo__trial_track_delivery(tempo_runtime_t *, tempo_runtime_t *, uint64_t);
int tempo__runtime_fail(tempo_runtime_t *, int, const char *format, ...);
int tempo__slots_new(const tempo_port_desc_t *, uint32_t, tempo_slot_t **, uint8_t **);
void tempo__slots_copy(tempo_slot_t *, const tempo_slot_t *, uint32_t);
int tempo__runtime_validate_outputs(tempo_runtime_t *, uint32_t);
void tempo__runtime_clear_queue(tempo_runtime_t *);
void tempo__runtime_clear_effects(tempo_runtime_t *);
int tempo__runtime_publish_effects(tempo_runtime_t *);
int tempo__runtime_enqueue(tempo_runtime_t *, tempo_message_t *);
int tempo__runtime_event_ready(tempo_runtime_t *, const tempo_message_t *);
void tempo__runtime_coordination_free(tempo_runtime_t *);
int tempo__runtime_coordination_reset(tempo_runtime_t *);
int tempo__event_tree_compile(tempo_runtime_t *);
const tempo_message_t *tempo__select_event(const tempo_runtime_t *,uint32_t *);
int tempo__next_instance(tempo_runtime_t *,uint64_t *);
bool tempo__scope_accepts(const tempo_scope_t *,uint32_t,const tempo_message_t *);
void tempo__ingress_clear(tempo_runtime_t *);
size_t tempo__scope_committed_count(const tempo_runtime_t *);
uint64_t tempo__scope_id(const tempo_scope_t *);
void tempo__scope_release_all(tempo_runtime_t *);
void tempo__scope_abandon(tempo_scope_t *);
int tempo__scope_validate_rewind(const tempo_scope_t *, const tempo_semantic_key_t *);
int tempo__composite_validate_restore(const void *, const tempo_semantic_key_t *);
void tempo__runtime_release_checkpoints(tempo_runtime_t *);
#endif
