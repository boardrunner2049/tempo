#ifndef TEMPO_EXCHANGE_H
#define TEMPO_EXCHANGE_H
#include "tempo/port.h"

#ifdef __cplusplus
extern "C" {
#endif

#define TEMPO_ABI_V2 2u
/* Initialize all versioned descriptors with this prefix. */
#define TEMPO_V2_INIT(type) .abi_version = TEMPO_ABI_V2, .struct_size = sizeof(type)

typedef enum tempo_communication_kind {
    TEMPO_COMM_LEGACY = 0, TEMPO_COMM_EVENT = 1, TEMPO_COMM_SAMPLED = 2
} tempo_communication_kind_t;
typedef enum tempo_sampling_rule {
    TEMPO_SAMPLE_NONE = 0, TEMPO_SAMPLE_CONSTANT = 1
} tempo_sampling_rule_t;

typedef struct tempo_connection_config {
    uint32_t abi_version, struct_size;
    tempo_communication_kind_t kind;
    tempo_sampling_rule_t sampling;
    tempo_time_t delay; /* Required physical delay; NEVER is invalid. */
} tempo_connection_config_t;

typedef union tempo_value_scalar {
    bool b;
    int64_t i64;
    float f32;
    double f64;
    uint64_t raw;
} tempo_value_scalar_t;

/* Scalar payloads have size=0, bytes=NULL. Bytes are copied by emit/inject;
 * callback views are borrowed for that callback only. No truncation. */
typedef struct tempo_payload {
    tempo_type_t type;
    uint32_t size;
    tempo_value_scalar_t scalar;
    const uint8_t *bytes;
} tempo_payload_t;

typedef struct tempo_semantic_key {
    tempo_tag_t tag;
    uint32_t source;       /* Lexical configured-name rank, not arrival order. */
    uint32_t destination;
    uint64_t emission;     /* Logical producer counter, included in snapshots. */
    uint32_t port, _reserved; /* Final fan-out tie-break: destination local port. */
} tempo_semantic_key_t;

/* Runtime-owned message; never serialize this pointer-containing structure.
 * Transmission IDs are allocated outside rollback state. Routing hops retain
 * identity and tags. Only modeled emission/delay changes the receive tag. */
typedef struct tempo_message {
    uint64_t instance, cause, trial;
    uint64_t epoch, origin_sequence; /* Producer stream, unchanged by routing. */
    uint32_t source, destination, source_port, destination_port;
    uint32_t connection, flags;
    tempo_tag_t production, receive;
    tempo_semantic_key_t order;
    tempo_payload_t value;
} tempo_message_t;
/* ROUTED source IDs belong to the emitting runtime; connection IDs belong to
 * the runtime owning that modeled connection (possibly an ancestor). These IDs
 * must not index the receiver plan. Destination/port address the receiving
 * runtime; the semantic key carries stable leaf identities across wrappers. */
#define TEMPO_MESSAGE_ROUTED      (1u << 3)
#define TEMPO_MESSAGE_TIMER       (1u << 0)
#define TEMPO_MESSAGE_PROVISIONAL (1u << 1)
#define TEMPO_MESSAGE_ACTIVATION  (1u << 2)

typedef struct tempo_sample_provenance {
    tempo_tag_t sample;
    tempo_time_t interval_start, interval_end;
    uint64_t generation;
    tempo_sampling_rule_t rule;
    uint32_t valid;
} tempo_sample_provenance_t;

TEMPO_API int tempo_semantic_key_compare(const tempo_semantic_key_t *a,
                                        const tempo_semantic_key_t *b);
/* Checked tag arithmetic. Positive physical delay starts microstep zero;
 * zero delay advances one microstep. NEVER input and overflow are errors. */
TEMPO_API int tempo_tag_after(tempo_tag_t production, tempo_time_t delay,
                             tempo_tag_t *receive);
#ifdef __cplusplus
}
#endif
#endif
