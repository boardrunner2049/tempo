/* Native exact-event example: one timer emits two identical occurrences. */
#include <tempo/tempo.h>
#include <stdio.h>
#include <string.h>

typedef struct {
    const tempo_adapter_context_t *context;
    unsigned source, count;
    tempo_tag_t last;
} counter;
static int initialize(void *self, const tempo_adapter_context_t *context,
                       tempo_capabilities_v2_t *actual)
{
    counter *c = self;
    c->context = context;
    if (c->source) {
        tempo_payload_t tick = {.type = TEMPO_TYPE_INT64, .scalar.i64 = 7};
        return tempo_schedule(context, 0, tempo_tag(3, 0), &tick);
    }
    return TEMPO_OK;
}
static int event(void *self, const tempo_message_t *message)
{
    counter *c = self;
    c->count++; c->last = message->receive;
    if (c->source) {
        int rc = tempo_emit(c->context, 0, message->receive, &message->value);
        if (rc < 0) return rc;
        return tempo_emit(c->context, 0, message->receive, &message->value);
    }
    return TEMPO_OK;
}
static const tempo_adapter_t adapter = {
    TEMPO_V2_INIT(tempo_adapter_t), .name = "counter",
    .capabilities = { TEMPO_V2_INIT(tempo_capabilities_v2_t),
        .features = TEMPO_FEATURE_EVENT | TEMPO_FEATURE_REGISTERED_WORK,
        .resolution = 1 },
    .initialize = initialize, .event = event
};
int main(int argc, char **argv)
{
    bool conservative = argc == 2 && !strcmp(argv[1], "--conservative");
    if (argc > 1 && !conservative) {
        fprintf(stderr, "usage: native_events [--conservative]\n"); return 2;
    }
    tempo_federation_spec_t *spec = tempo_spec_new();
    tempo_plan_t *plan = NULL;
    tempo_runtime_t *runtime = NULL;
    tempo_diagnostics_t diagnostic;
    counter source = {.source = 1}, sink = {0};
    uint32_t source_id, sink_id;
    int result = 1;
    if (!spec) return 1;
#define REQUIRE(call) do { if ((call) < 0) goto cleanup; } while (0)
    REQUIRE(tempo_spec_set_policy(spec, conservative ? "conservative" : "event"));
    REQUIRE(tempo_spec_set_end_time(spec, 10));
    REQUIRE(tempo_spec_add_participant(spec, "source", "counter", &source_id));
    REQUIRE(tempo_spec_add_participant(spec, "sink", "counter", &sink_id));
    REQUIRE(tempo_spec_add_port(spec, source_id, "timer", TEMPO_PORT_INPUT, TEMPO_TYPE_INT64, 0, NULL));
    REQUIRE(tempo_spec_add_port(spec, source_id, "out", TEMPO_PORT_OUTPUT, TEMPO_TYPE_INT64, 0, NULL));
    REQUIRE(tempo_spec_add_port(spec, sink_id, "in", TEMPO_PORT_INPUT, TEMPO_TYPE_INT64, 0, NULL));
    tempo_connection_config_t connection = { TEMPO_V2_INIT(tempo_connection_config_t), .kind = TEMPO_COMM_EVENT, .delay = 0 };
    REQUIRE(tempo_spec_connect(spec, "source.out", "sink.in", &connection, NULL));
    plan = tempo_compile(spec, &diagnostic);
    if (!plan) { fprintf(stderr, "%s\n", diagnostic.message); goto cleanup; }
    tempo_runtime_config_t config = { TEMPO_V2_INIT(tempo_runtime_config_t), .end = 10,
        .work_budget = 16, .max_microsteps = 16, .max_payload = 4096,
        .max_pending = 100, .diagnostic_capacity = 100 };
    runtime = tempo_runtime_new(plan, &config);
    if (!runtime) goto cleanup;
    REQUIRE(tempo_runtime_bind(runtime, source_id, &adapter, &source));
    REQUIRE(tempo_runtime_bind(runtime, sink_id, &adapter, &sink));
    tempo_conservative_config_t coordination = {TEMPO_V2_INIT(tempo_conservative_config_t), .window = 1, .stall_limit = 8};
    REQUIRE(tempo_runtime_start(runtime, conservative ? tempo_conservative_policy() : tempo_event_policy(),
                                conservative ? &coordination : NULL));
    if (tempo_runtime_run(runtime) != TEMPO_COMPLETE) goto cleanup;
    printf("sink count=%u, last tag=%llu:%u, committed events=%zu\n",
           sink.count, (unsigned long long)sink.last.time, sink.last.microstep,
           tempo_runtime_committed_count(runtime));
    result = sink.count != 2 || sink.last.time != 3 || sink.last.microstep != 1;
cleanup:
    if (result && runtime) fprintf(stderr, "%s\n", tempo_runtime_error(runtime));
    tempo_runtime_free(runtime); tempo_plan_free(plan); tempo_spec_free(spec);
    return result;
}
