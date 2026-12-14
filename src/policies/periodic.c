/* Periodic policy uses the public lazy activation and event services. */
#include "tempo/periodic.h"
#include <stdlib.h>
typedef struct { tempo_runtime_t *runtime; } periodic_policy_state;
static int describe(const void *configuration, tempo_policy_requirements_t *out)
{
    const tempo_periodic_config_t *c = configuration;
    if (!c || c->abi_version != TEMPO_ABI_V2 || c->struct_size != sizeof(*c) ||
        !c->activations || !c->count || c->sample_phase != TEMPO_SAMPLE_BEFORE_INSTANT) return TEMPO_ERR_CONFIG;
    *out = (tempo_policy_requirements_t){ TEMPO_V2_INIT(tempo_policy_requirements_t),
        .participant_features = TEMPO_FEATURE_REGISTERED_WORK,
        .communication_kinds = (1u << TEMPO_COMM_EVENT) | (1u << TEMPO_COMM_SAMPLED) };
    return TEMPO_OK;
}
static int validate(tempo_runtime_t *r, const void *configuration)
{
    return tempo_runtime_enable_periodic(r, configuration);
}
static int create(tempo_runtime_t *r, const void *configuration, void **out)
{
    periodic_policy_state *s = malloc(sizeof(*s));
    if (!s) return TEMPO_ERR_NO_MEMORY;
    s->runtime = r; *out = s; return TEMPO_OK;
}
static int progress(void *self, uint32_t budget)
{
    periodic_policy_state *s = self;
    for (uint32_t i=0; i<budget; i++) {
        int rc = tempo_runtime_dispatch(s->runtime);
        if (rc != TEMPO_PROGRESSED) return rc;
    }
    return TEMPO_PROGRESSED;
}
static int reset(void *self) { return TEMPO_OK; }
static void destroy(void *self) { free(self); }
const tempo_policy_t *tempo_periodic_policy(void)
{
    static const tempo_policy_t policy = { TEMPO_V2_INIT(tempo_policy_t), .name = "periodic",
        .describe_requirements = describe, .validate = validate, .create = create,
        .progress = progress, .reset = reset, .destroy = destroy };
    return &policy;
}
