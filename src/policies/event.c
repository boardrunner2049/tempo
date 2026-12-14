/* Reference policy deliberately includes installed public headers only. */
#include "tempo/runtime.h"
#include "tempo/results.h"
#include <stdlib.h>

typedef struct { tempo_runtime_t *runtime; } event_policy_state;
static int describe(const void *configuration, tempo_policy_requirements_t *out)
{
    if (configuration) return TEMPO_ERR_CONFIG;
    *out = (tempo_policy_requirements_t){ TEMPO_V2_INIT(tempo_policy_requirements_t),
        .participant_features = TEMPO_FEATURE_EVENT | TEMPO_FEATURE_REGISTERED_WORK,
        .communication_kinds = 1u << TEMPO_COMM_EVENT };
    return TEMPO_OK;
}
static int validate(tempo_runtime_t *r, const void *configuration)
{
    (void)configuration; return tempo_runtime_enable_results(r);
}
static int create(tempo_runtime_t *r, const void *configuration, void **out)
{
    (void)configuration;
    event_policy_state *state = malloc(sizeof(*state));
    if (!state) return TEMPO_ERR_NO_MEMORY;
    state->runtime = r; *out = state; return TEMPO_OK;
}
static int progress(void *opaque, uint32_t budget)
{
    event_policy_state *state = opaque;
    for (uint32_t i = 0; i < budget; i++) {
        int rc = tempo_runtime_dispatch(state->runtime);
        if (rc != TEMPO_PROGRESSED) return rc;
    }
    return TEMPO_PROGRESSED;
}
static int reset(void *state) { (void)state; return TEMPO_OK; }
static void destroy(void *state) { free(state); }
static int save_state(void *self,void **token,size_t *bytes)
{
    *token=malloc(1); *bytes=1; return *token?TEMPO_OK:TEMPO_ERR_NO_MEMORY;
}
static int restore_state(void *self,const void *token) { return TEMPO_OK; }
static void release_state(void *self,void *token) { free(token); }
const tempo_policy_t *tempo_event_policy(void)
{
    static const tempo_policy_t policy = { TEMPO_V2_INIT(tempo_policy_t),
        .name = "event", .describe_requirements = describe, .validate = validate,
        .create = create, .progress = progress, .reset = reset, .destroy = destroy,
        .save_state=save_state,.restore_state=restore_state,.release_state=release_state };
    return &policy;
}
