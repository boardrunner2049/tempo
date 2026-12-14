/* An out-of-tree director using only the installed public ABI. */
#include <tempo/tempo.h>
#include <stdlib.h>

typedef struct { tempo_runtime_t *runtime; } tag_slice;
static int requirements(const void *config, tempo_policy_requirements_t *out)
{
    if (config) return TEMPO_ERR_CONFIG;
    *out = (tempo_policy_requirements_t){TEMPO_V2_INIT(tempo_policy_requirements_t),
        .participant_features = TEMPO_FEATURE_EVENT | TEMPO_FEATURE_REGISTERED_WORK,
        .communication_kinds = 1u << TEMPO_COMM_EVENT};
    return TEMPO_OK;
}
static int validate(tempo_runtime_t *runtime, const void *config)
{
    (void)config;
    return tempo_runtime_enable_results(runtime);
}
static int create(tempo_runtime_t *runtime, const void *config, void **out)
{
    (void)config;
    *out = NULL;
    tag_slice *state = malloc(sizeof(*state));
    if (!state) return TEMPO_ERR_NO_MEMORY;
    state->runtime = runtime;
    *out = state;
    return TEMPO_OK;
}
static int progress(void *opaque, uint32_t budget)
{
    tag_slice *state = opaque;
    const tempo_message_t *first = tempo_runtime_peek(state->runtime);
    if (!first) return tempo_runtime_dispatch(state->runtime);
    /* Yield on a physical-time change, or the fairness budget. The runtime
     * retains exact event order, boundary closure, limits and ownership. */
    tempo_time_t time = first->receive.time;
    for (uint32_t n = 0; n < budget; n++) {
        const tempo_message_t *next = tempo_runtime_peek(state->runtime);
        if (next && next->receive.time != time) return TEMPO_PROGRESSED;
        int rc = tempo_runtime_dispatch(state->runtime);
        if (rc != TEMPO_PROGRESSED) return rc;
    }
    return TEMPO_PROGRESSED;
}
static int reset(void *opaque) { (void)opaque; return TEMPO_OK; }
static void destroy(void *opaque) { free(opaque); }
const tempo_policy_t *tempo_example_policy(void)
{
    static const tempo_policy_t policy = {TEMPO_V2_INIT(tempo_policy_t),
        .name = "external", .describe_requirements = requirements,
        .validate = validate, .create = create, .progress = progress,
        .reset = reset, .destroy = destroy};
    return &policy;
}
