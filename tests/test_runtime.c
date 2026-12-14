/* Behavioral acceptance tests use only the installed public API. */
#include "tempo/tempo.h"
#include "tempo_test.h"
#include <math.h>

typedef struct {
    const tempo_adapter_context_t *ctx;
    uint64_t count, checksum;
    bool forward, fail_init, fail_event, timers;
    unsigned releases, destroys;
} model;
typedef struct { uint64_t count, checksum; } saved_model;
static int initialize(void *self, const tempo_adapter_context_t *ctx, tempo_capabilities_v2_t *actual)
{
    model *m = self; m->ctx = ctx;
    if (m->fail_init) return TEMPO_ERR_PARTICIPANT;
    if (m->timers) {
        tempo_payload_t one = {.type = TEMPO_TYPE_INT64, .scalar.i64 = 1};
        int rc = tempo_schedule(ctx, 0, tempo_tag(0, 0), &one);
        if (rc < 0) return rc;
        return tempo_schedule(ctx, 0, tempo_tag(7, 0), &one);
    }
    return TEMPO_OK;
}
static int event(void *self, const tempo_message_t *message)
{
    model *m = self;
    m->count++;
    if (message->value.type == TEMPO_TYPE_BYTES)
        for (uint32_t i = 0; i < message->value.size; i++) m->checksum += message->value.bytes[i];
    if (m->forward) {
        int rc = tempo_emit(m->ctx, 0, message->receive, &message->value);
        if (rc < 0) return rc;
    }
    return m->fail_event ? TEMPO_ERR_PARTICIPANT : TEMPO_OK;
}
static int save(void *self, void **token, size_t *bytes)
{
    model *m = self;
    saved_model *s = malloc(sizeof(*s));
    if (!s) return TEMPO_ERR_NO_MEMORY;
    *s = (saved_model){m->count, m->checksum}; *token = s; *bytes = sizeof(*s);
    return TEMPO_OK;
}
static int restore(void *self, const void *token)
{
    model *m = self; const saved_model *s = token;
    m->count = s->count; m->checksum = s->checksum; return TEMPO_OK;
}
static void release(void *self, void *token) { ((model *)self)->releases++; free(token); }
static int reset(void *self)
{
    model *m = self; m->count = m->checksum = 0;
    return initialize(self, m->ctx, NULL);
}
static void destroy(void *self) { ((model *)self)->destroys++; }
static const tempo_adapter_t adapter = {
    TEMPO_V2_INIT(tempo_adapter_t), .name = "counter",
    .capabilities = { TEMPO_V2_INIT(tempo_capabilities_v2_t),
        .features = TEMPO_FEATURE_EVENT | TEMPO_FEATURE_REGISTERED_WORK |
                    TEMPO_FEATURE_RESTORE_COMPLETE | TEMPO_FEATURE_REPLAYABLE |
                    TEMPO_FEATURE_STAGED_EFFECTS | TEMPO_FEATURE_RESET,
        .resolution = 1 },
    .initialize = initialize, .event = event, .save_state = save,
    .restore_state = restore, .release_state = release, .reset = reset, .destroy = destroy
};
static tempo_runtime_config_t config(uint32_t diagnostics)
{
    return (tempo_runtime_config_t){ TEMPO_V2_INIT(tempo_runtime_config_t),
        .end = 10, .work_budget = 1, .max_microsteps = 8,
        .max_payload = 32, .max_pending = 64, .diagnostic_capacity = diagnostics };
}
static tempo_plan_t *graph(unsigned n, bool cycle, bool reverse, tempo_type_t type)
{
    tempo_federation_spec_t *spec = tempo_spec_new();
    CHECK_I(tempo_spec_set_policy(spec, "external"), TEMPO_OK);
    CHECK_I(tempo_spec_set_end_time(spec, 10), TEMPO_OK);
    CHECK_I(tempo_spec_set_quantum(spec, 1), TEMPO_OK);
    uint32_t ids[3];
    const char *names[] = {"a", "b", "c"};
    CHECK(n <= 3);
    for (unsigned i = 0; i < n; i++) {
        unsigned j = reverse ? n - i - 1 : i;
        CHECK_I(tempo_spec_add_participant(spec, names[j], "counter", &ids[j]), TEMPO_OK);
        CHECK_I(tempo_spec_add_port(spec, ids[j], "in", TEMPO_PORT_INPUT, type, type == TEMPO_TYPE_BYTES ? 4 : 0, NULL), TEMPO_OK);
        CHECK_I(tempo_spec_add_port(spec, ids[j], "out", TEMPO_PORT_OUTPUT, type, type == TEMPO_TYPE_BYTES ? 4 : 0, NULL), TEMPO_OK);
    }
    tempo_connection_config_t connection = { TEMPO_V2_INIT(tempo_connection_config_t), .kind = TEMPO_COMM_EVENT };
    for (unsigned i = 0; i < n - 1 + (unsigned)cycle; i++) {
        char src[16], dst[16];
        snprintf(src, sizeof(src), "%s.out", names[i]);
        snprintf(dst, sizeof(dst), "%s.in", names[(i + 1) % n]);
        CHECK_I(tempo_spec_connect(spec, src, dst, &connection, NULL), TEMPO_OK);
    }
    tempo_diagnostics_t diag;
    tempo_plan_t *plan = tempo_compile(spec, &diag);
    if (!plan) { fprintf(stderr, "compile: %s\n", diag.message); exit(1); }
    tempo_spec_free(spec); return plan;
}
static uint32_t participant(const tempo_plan_t *p, const char *name)
{
    for (uint32_t i = 0; i < tempo_plan_n_participants(p); i++)
        if (!strcmp(tempo_plan_participant_name(p, i), name)) return i;
    return TEMPO_ID_ANY;
}
static void repeated_events_and_reset(void)
{
    tempo_semantic_key_t reference[6] = {0};
    for (unsigned selected = 0; selected < 2; selected++)
    for (unsigned reverse = 0; reverse < 2; reverse++) {
        tempo_plan_t *p = graph(3, false, reverse, TEMPO_TYPE_INT64);
        tempo_runtime_config_t cfg = config(reverse ? 2 : 0);
        tempo_runtime_t *r = tempo_runtime_new(p, &cfg);
        model models[3] = {{0}};
        uint32_t a = participant(p, "a"), b = participant(p, "b"), c = participant(p, "c");
        models[a].forward = models[b].forward = true;
        for (uint32_t i = 0; i < 3; i++) CHECK_I(tempo_runtime_bind(r, i, &adapter, &models[i]), TEMPO_OK);
        tempo_payload_t one = {.type = TEMPO_TYPE_INT64, .scalar.i64 = 1};
        CHECK_I(tempo_runtime_inject(r, a, 0, tempo_tag(3, 0), &one), TEMPO_OK);
        CHECK_I(tempo_runtime_inject(r, a, 0, tempo_tag(3, 0), &one), TEMPO_OK);
        CHECK_I(tempo_runtime_inject(r, a, 0, tempo_tag(10, 0), &one), TEMPO_OK);
        tempo_conservative_config_t conservative = {TEMPO_V2_INIT(tempo_conservative_config_t), .window = 1, .stall_limit = 8};
        CHECK_I(tempo_runtime_start(r, selected ? tempo_conservative_policy() : tempo_event_policy(),
                                    selected ? &conservative : NULL), TEMPO_OK);
        for (unsigned replay = 0; replay < 2; replay++) {
            CHECK_I(tempo_runtime_run(r), TEMPO_COMPLETE);
            CHECK_U64(models[a].count, 2); CHECK_U64(models[b].count, 2); CHECK_U64(models[c].count, 2);
            CHECK_U64(tempo_runtime_committed_count(r), 6);
            CHECK_U64(tempo_runtime_peek(r)->receive.time, 10); /* Half-open end. */
            for (unsigned i = 0; i < 6; i++) {
                const tempo_message_t *m = tempo_runtime_committed_event(r, i);
                CHECK_U64(m->receive.time, 3); CHECK_U64(m->receive.microstep, i / 2);
                if (!reverse && !replay) reference[i] = m->order;
                else CHECK_I(tempo_semantic_key_compare(&reference[i], &m->order), 0);
                if (i) CHECK(m->instance != tempo_runtime_committed_event(r, i - 1)->instance);
                if (i >= 2) CHECK(m->cause != 0);
            }
            if (reverse) CHECK(tempo_runtime_statistics(r).diagnostic_dropped > 0);
            if (!replay) CHECK_I(tempo_runtime_reset(r), TEMPO_OK);
        }
        tempo_runtime_free(r);
        for (unsigned i = 0; i < 3; i++) CHECK_U64(models[i].destroys, 1);
        tempo_plan_free(p);
    }
}
static void nonquiescent_cycle(void)
{
    tempo_plan_t *p = graph(2, true, false, TEMPO_TYPE_INT64);
    tempo_runtime_config_t cfg = config(16);
    tempo_runtime_t *r = tempo_runtime_new(p, &cfg);
    model models[2] = {{.forward = true}, {.forward = true}};
    for (unsigned i = 0; i < 2; i++) CHECK_I(tempo_runtime_bind(r, i, &adapter, &models[i]), TEMPO_OK);
    tempo_payload_t one = {.type = TEMPO_TYPE_INT64, .scalar.i64 = 1};
    CHECK_I(tempo_runtime_inject(r, 0, 0, tempo_tag(0, 0), &one), TEMPO_OK);
    CHECK_I(tempo_runtime_start(r, tempo_event_policy(), NULL), TEMPO_OK);
    CHECK_I(tempo_runtime_run(r), TEMPO_ERR_NON_CONVERGENT);
    CHECK(strstr(tempo_runtime_error(r), "cycle at 0:9") != NULL);
    CHECK_U64(models[0].count + models[1].count, 9);
    tempo_runtime_free(r); tempo_plan_free(p);
}
static void checkpoint_ownership_and_replay(void)
{
    tempo_plan_t *p = graph(1, false, false, TEMPO_TYPE_INT64);
    tempo_runtime_config_t cfg = config(32);
    tempo_runtime_t *r = tempo_runtime_new(p, &cfg);
    model m = {0};
    CHECK_I(tempo_runtime_bind(r, 0, &adapter, &m), TEMPO_OK);
    tempo_payload_t one = {.type = TEMPO_TYPE_INT64, .scalar.i64 = 1};
    CHECK_I(tempo_runtime_inject(r, 0, 0, tempo_tag(0, 0), &one), TEMPO_OK);
    CHECK_I(tempo_runtime_start(r, tempo_event_policy(), NULL), TEMPO_OK);
    tempo_checkpoint_t *cp = NULL;
    CHECK_I(tempo_participant_save(r, 0, &cp), TEMPO_OK);
    /* Corrupt the fixture's private state, then verify behavioral recovery. */
    m.count = 100;
    CHECK_I(tempo_participant_restore(r, cp), TEMPO_OK);
    CHECK_I(tempo_runtime_run(r), TEMPO_COMPLETE);
    CHECK_U64(m.count, 1);
    /* Even a checkpoint at the same physical tag cannot undo commitment. */
    CHECK_I(tempo_participant_restore(r, cp), TEMPO_ERR_STATE);
    CHECK(strstr(tempo_runtime_error(r), "committed frontier") != NULL);
    tempo_runtime_free(r); /* Unreleased tokens are reclaimed before destroy. */
    CHECK_U64(m.releases, 1); CHECK_U64(m.destroys, 1);
    tempo_plan_free(p);
}
static void bytes_are_owned_and_bounded(void)
{
    tempo_plan_t *p = graph(2, false, false, TEMPO_TYPE_BYTES);
    tempo_runtime_config_t cfg = config(0);
    tempo_runtime_t *r = tempo_runtime_new(p, &cfg);
    model models[2] = {{.forward = true}, {0}};
    for (unsigned i = 0; i < 2; i++) CHECK_I(tempo_runtime_bind(r, i, &adapter, &models[i]), TEMPO_OK);
    uint8_t data[] = {1, 2, 3, 4};
    tempo_payload_t bytes = {.type = TEMPO_TYPE_BYTES, .size = 4, .bytes = data};
    CHECK_I(tempo_runtime_inject(r, 0, 0, tempo_tag(2, 0), &bytes), TEMPO_OK);
    memset(data, 99, sizeof(data));
    CHECK_I(tempo_runtime_start(r, tempo_event_policy(), NULL), TEMPO_OK);
    CHECK_I(tempo_runtime_run(r), TEMPO_COMPLETE);
    CHECK_U64(models[0].checksum, 10); CHECK_U64(models[1].checksum, 10);
    CHECK_U64(tempo_runtime_committed_event(r, 1)->value.bytes[0], 1);
    tempo_runtime_free(r);
    r = tempo_runtime_new(p, &cfg);
    bytes.size = 5;
    CHECK_I(tempo_runtime_inject(r, 0, 0, tempo_tag(2, 0), &bytes), TEMPO_ERR_OVERFLOW);
    CHECK_U64(tempo_runtime_committed_count(r), 0);
    tempo_runtime_free(r); tempo_plan_free(p);
}
static int unsafe_requirements(const void *cfg, tempo_policy_requirements_t *out)
{
    *out = (tempo_policy_requirements_t){TEMPO_V2_INIT(tempo_policy_requirements_t),
        .participant_features = TEMPO_FEATURE_EVENT, .communication_kinds = 1u << TEMPO_COMM_EVENT};
    return TEMPO_OK;
}
static void invalid_configuration_and_atomic_failure(void)
{
    tempo_federation_spec_t *s = tempo_spec_new();
    tempo_connection_config_t bad = { TEMPO_V2_INIT(tempo_connection_config_t), .kind = TEMPO_COMM_EVENT, .sampling = TEMPO_SAMPLE_CONSTANT };
    CHECK_I(tempo_spec_connect(s, "a.out", "b.in", &bad, NULL), TEMPO_ERR_CONFIG);
    bad.sampling = TEMPO_SAMPLE_NONE; bad.delay = TEMPO_TIME_NEVER;
    CHECK_I(tempo_spec_connect(s, "a.out", "b.in", &bad, NULL), TEMPO_ERR_CONFIG);
    tempo_spec_free(s);
    tempo_plan_t *p = graph(2, false, false, TEMPO_TYPE_INT64);
    tempo_runtime_config_t cfg = config(16);
    tempo_runtime_t *r = tempo_runtime_new(p, &cfg);
    model models[2] = {{.forward = true, .fail_event = true}, {0}};
    for (unsigned i = 0; i < 2; i++) CHECK_I(tempo_runtime_bind(r, i, &adapter, &models[i]), TEMPO_OK);
    tempo_payload_t one = {.type = TEMPO_TYPE_INT64, .scalar.i64 = 1};
    CHECK_I(tempo_runtime_inject(r, 0, 0, tempo_tag(1, 0), &one), TEMPO_OK);
    CHECK_I(tempo_runtime_start(r, tempo_event_policy(), NULL), TEMPO_OK);
    CHECK_I(tempo_runtime_run(r), TEMPO_ERR_PARTICIPANT);
    CHECK_U64(models[1].count, 0); CHECK_U64(tempo_runtime_committed_count(r), 0);
    CHECK(tempo_runtime_peek(r) == NULL); /* Failed callback's output stayed private. */
    tempo_runtime_free(r);
    r = tempo_runtime_new(p, &cfg);
    tempo_adapter_t broken = adapter;
    broken.release_state = NULL;
    CHECK_I(tempo_runtime_bind(r, 0, &broken, &models[0]), TEMPO_ERR_UNSUPPORTED);
    tempo_runtime_free(r);
    CHECK_U64(models[0].destroys, 1); /* Failed bind did not take ownership. */
    r = tempo_runtime_new(p, &cfg);
    broken = adapter; broken.capabilities.features &= ~TEMPO_FEATURE_REGISTERED_WORK;
    CHECK_I(tempo_runtime_bind(r, 0, &broken, &models[0]), TEMPO_OK);
    CHECK_I(tempo_runtime_bind(r, 1, &adapter, &models[1]), TEMPO_OK);
    CHECK_I(tempo_runtime_start(r, tempo_event_policy(), NULL), TEMPO_ERR_UNSUPPORTED);
    CHECK(strstr(tempo_runtime_error(r), "policy 'event': participant 'a'") != NULL);
    tempo_runtime_free(r);
    r = tempo_runtime_new(p, &cfg);
    CHECK_I(tempo_runtime_bind(r, 0, &broken, &models[0]), TEMPO_OK);
    CHECK_I(tempo_runtime_bind(r, 1, &adapter, &models[1]), TEMPO_OK);
    tempo_policy_t unsafe = *tempo_event_policy();
    unsafe.describe_requirements = unsafe_requirements;
    CHECK_I(tempo_runtime_start(r, &unsafe, NULL), TEMPO_OK);
    CHECK_I(tempo_runtime_run(r), TEMPO_ERR_UNSUPPORTED);
    CHECK(strstr(tempo_runtime_error(r), "uncoordinated dispatch requires REGISTERED_WORK") != NULL);
    tempo_runtime_free(r); tempo_plan_free(p);
}
static void registered_timers_and_partial_initialization(void)
{
    tempo_plan_t *p = graph(1, false, false, TEMPO_TYPE_INT64);
    tempo_runtime_config_t cfg = config(0);
    tempo_runtime_t *r = tempo_runtime_new(p, &cfg);
    model m = {.timers = true};
    CHECK_I(tempo_runtime_bind(r, 0, &adapter, &m), TEMPO_OK);
    CHECK_I(tempo_runtime_start(r, tempo_event_policy(), NULL), TEMPO_OK);
    CHECK_I(tempo_runtime_progress(r), TEMPO_PROGRESSED); /* budget=1 */
    CHECK_U64(m.count, 1);
    CHECK_I(tempo_runtime_run(r), TEMPO_COMPLETE);
    CHECK_U64(m.count, 2);
    CHECK_U64(tempo_runtime_committed_event(r, 0)->receive.time, 0);
    CHECK_U64(tempo_runtime_committed_event(r, 1)->receive.time, 7);
    CHECK_I(tempo_runtime_reset(r), TEMPO_OK);
    CHECK_I(tempo_runtime_run(r), TEMPO_COMPLETE);
    CHECK_U64(m.count, 2);
    tempo_runtime_free(r);
    CHECK_U64(m.destroys, 1);
    m.fail_init = true;
    r = tempo_runtime_new(p, &cfg);
    CHECK_I(tempo_runtime_bind(r, 0, &adapter, &m), TEMPO_OK);
    CHECK_I(tempo_runtime_start(r, tempo_event_policy(), NULL), TEMPO_ERR_PARTICIPANT);
    tempo_runtime_free(r);
    CHECK_U64(m.destroys, 2);
    tempo_plan_free(p);
}
static void time_contract(void)
{
    tempo_tag_t out;
    CHECK_I(tempo_tag_after(tempo_tag(3, 9), 0, &out), TEMPO_OK);
    CHECK_U64(out.time, 3); CHECK_U64(out.microstep, 10);
    CHECK_I(tempo_tag_after(tempo_tag(3, 9), 2, &out), TEMPO_OK);
    CHECK_U64(out.time, 5); CHECK_U64(out.microstep, 0);
    CHECK_I(tempo_tag_after(tempo_tag(3, UINT32_MAX), 0, &out), TEMPO_ERR_OVERFLOW);
    CHECK_I(tempo_tag_after(tempo_tag(TEMPO_TIME_NEVER - 1, 0), 1, &out), TEMPO_ERR_OVERFLOW);
    tempo_bound_t bound = {.tag = {5, 0, 0}, .known = 1, .phase = TEMPO_PRE_EVENT};
    CHECK(tempo_bound_closes(&bound, tempo_tag(4, 99)));
    CHECK(!tempo_bound_closes(&bound, tempo_tag(5, 0)));
    bound.phase = TEMPO_CLOSED_BOUNDARY;
    CHECK(tempo_bound_closes(&bound, tempo_tag(5, 0)));
    bound.known = 0; bound.tag.time = TEMPO_TIME_NEVER;
    CHECK(!tempo_bound_closes(&bound, tempo_tag(5, 0)));
}
int main(void)
{
    RUN(repeated_events_and_reset);
    RUN(nonquiescent_cycle);
    RUN(checkpoint_ownership_and_replay);
    RUN(bytes_are_owned_and_bounded);
    RUN(invalid_configuration_and_atomic_failure);
    RUN(time_contract);
    RUN(registered_timers_and_partial_initialization);
    return TEST_RESULT();
}
