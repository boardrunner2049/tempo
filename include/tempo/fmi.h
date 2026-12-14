#ifndef TEMPO_FMI_H
#define TEMPO_FMI_H
#include "tempo/adapter.h"
#include "tempo/federation.h"
#ifdef __cplusplus
extern "C" {
#endif
/* Optional libtempo_fmi, Linux Float64 scalar Co-Simulation profile. Input is an
 * absolute extracted FMU directory; extraction is a setup operation, never an event loop.
 * Bind all exported input/output ports by their XML names. Event-mode FMUs also
 * require an unconnected INT64 input named __fmi_event for internal boundaries.
 * No clocks, arrays, structural parameters, binary/string ports or algebraic
 * reevaluation. Ordinary parameters retain the FMU defaults. */
typedef struct tempo_fmi tempo_fmi_t;
typedef struct tempo_fmi_config {
    uint32_t abi_version, struct_size;
    const char *directory;
    /* Explicit model assurance: complete FMU state includes all relevant state,
     * replay is deterministic and no external irreversible side effects occur.
     * Required before advertising Tempo restoration/staged effects. */
    uint32_t replay_safe, max_event_iterations;
    uint64_t checkpoint_budget; /* reserved bytes per opaque FMU state */
    double time_tolerance_ns; /* positive, <0.5; representational noise only */
} tempo_fmi_config_t;
/* Returns an owned, unbound instance. On failure *out=NULL and error is written
 * when capacity>0. Successful runtime_bind transfers destroy responsibility;
 * otherwise caller frees. Descriptor and error text are borrowed until free. */
TEMPO_API int tempo_fmi_open(const tempo_fmi_config_t *,tempo_fmi_t **out,char *error,size_t capacity);
TEMPO_API const tempo_adapter_t *tempo_fmi_adapter(const tempo_fmi_t *);
TEMPO_API const char *tempo_fmi_error(const tempo_fmi_t *);
TEMPO_API void tempo_fmi_free(tempo_fmi_t *);
/* Add the exact XML port set (including private boundary port) to a spec. */
TEMPO_API int tempo_fmi_add_ports(const tempo_fmi_t *,tempo_federation_spec_t *,uint32_t participant);
#ifdef __cplusplus
}
#endif
#endif
