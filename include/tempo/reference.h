#ifndef TEMPO_REFERENCE_H
#define TEMPO_REFERENCE_H
#include "tempo/adapter.h"
#ifdef __cplusplus
extern "C" {
#endif
/* Small deterministic native models for runnable configurations. All have
 * FLOAT64 inputs `in` (sampled) and `command` (event), and output `out`.
 * INTEGRATOR: x += seconds * (gain*(in + held_command) + bias).
 * ALGEBRAIC: out = bias + gain*in; evaluate does not alter model state/time.
 * COUNTER: each event adds gain*payload+bias; each tick adds gain*(1+in)+bias.
 * Initial out=x=initial. No hidden timers or external I/O. Exact events are
 * emitted only by COUNTER when emit_events=1 (one occurrence per transition).
 * Runtime owns values, queues and emission counters; snapshots own only model
 * state. Restoring the model never replaces runtime inbound knowledge. */
typedef enum tempo_reference_kind {
    TEMPO_REFERENCE_INTEGRATOR = 1, TEMPO_REFERENCE_ALGEBRAIC = 2,
    TEMPO_REFERENCE_COUNTER = 3
} tempo_reference_kind_t;
typedef struct tempo_reference_config {
    uint32_t abi_version, struct_size;
    tempo_reference_kind_t kind;
    uint32_t emit_events;
    double initial, gain, bias;
} tempo_reference_config_t;
typedef struct tempo_reference tempo_reference_t;
/* Copies configuration. Caller frees on bind failure; successful runtime bind
 * transfers destruction. Descriptor remains valid until instance destruction. */
TEMPO_API int tempo_reference_new(const tempo_reference_config_t *, tempo_reference_t **);
TEMPO_API const tempo_adapter_t *tempo_reference_adapter(const tempo_reference_t *);
TEMPO_API void tempo_reference_free(tempo_reference_t *);
#ifdef __cplusplus
}
#endif
#endif
