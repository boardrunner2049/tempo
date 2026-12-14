#include "tempo/tempo.h"
#include "tempo_test.h"

typedef struct model {
    const tempo_adapter_context_t *ctx;
    tempo_time_t time, event_time, delivered;
    double integral;
    unsigned source, emitted, deliveries, overshoot, blocked, repeats;
    const struct model *peer;
} model;
static int init(void *self, const tempo_adapter_context_t *ctx, tempo_capabilities_v2_t *actual)
{
    model *m = self; m->ctx = ctx; m->time = ctx->start.time; return TEMPO_OK;
}
static int react(void *self, const tempo_message_t *event)
{
    model *m = self;
    if (m->time != event->receive.time) return TEMPO_ERR_PARTICIPANT;
    if (m->peer && m->peer->emitted != m->peer->repeats) return TEMPO_ERR_PARTICIPANT;
    m->delivered = event->receive.time; m->deliveries++;
    return TEMPO_OK;
}
static int advance(void *self, const tempo_time_grant_t *grant, tempo_step_result_t *out)
{
    model *m = self;
    *out = (tempo_step_result_t){.request_id = grant->request_id, .reached = grant->allowed,
                                 .phase = grant->phase, .reason = TEMPO_TARGET_REACHED};
    if (m->blocked) {
        out->reached = tempo_tag(m->time, 0); out->phase = TEMPO_PRE_EVENT; out->reason = TEMPO_BLOCKED;
        return TEMPO_OK;
    }
    if (m->overshoot) { out->reached.time++; return TEMPO_OK; }
    if (m->source && m->emitted < (m->repeats ? m->repeats : 1) &&
        (grant->allowed.time > m->event_time ||
         (grant->allowed.time == m->event_time && grant->phase == TEMPO_CLOSED_BOUNDARY))) {
        m->time = m->event_time; m->emitted++;
        out->reached = tempo_tag(m->time, 0); out->phase = m->emitted < m->repeats ? TEMPO_PRE_EVENT : TEMPO_CLOSED_BOUNDARY; out->reason = TEMPO_EVENT;
        if (m->ctx->n_outputs) {
            tempo_payload_t one = {.type = TEMPO_TYPE_FLOAT64, .scalar.f64 = 1.0};
            return tempo_emit(m->ctx, 0, out->reached, &one);
        }
        return TEMPO_OK;
    }
    if (!m->source && m->ctx->n_inputs)
        m->integral += (double)(grant->allowed.time - m->time) * m->ctx->inputs[0].scalar.f64;
    m->time = grant->allowed.time;
    return TEMPO_OK;
}
static int intrinsic(void *self, tempo_bound_t *out)
{
    model *m = self;
    *out = (tempo_bound_t){.known = 1, .tag = {TEMPO_TIME_NEVER, 0, 0}, .phase = TEMPO_PRE_EVENT};
    if (m->source && m->emitted < (m->repeats ? m->repeats : 1)) out->tag.time = m->event_time;
    return TEMPO_OK;
}
static int prediction(void *self, tempo_tag_t *out)
{
    model *m = self;
    /* Deliberately later than the true output: prediction is not a promise. */
    *out = tempo_tag(m->emitted ? TEMPO_TIME_NEVER : 900000, 0); return TEMPO_OK;
}
static int reset(void *self)
{
    model *m = self;
    m->time = m->ctx->start.time; m->delivered = m->emitted = m->deliveries = 0; m->integral = 0;
    return TEMPO_OK;
}
static const tempo_adapter_t adapter = {
    TEMPO_V2_INIT(tempo_adapter_t), .name = "source_or_integrator",
    .capabilities = {TEMPO_V2_INIT(tempo_capabilities_v2_t),
        .features = TEMPO_FEATURE_EVENT | TEMPO_FEATURE_VARIABLE_STEP | TEMPO_FEATURE_PRE_EVENT |
                    TEMPO_FEATURE_EARLY_RETURN | TEMPO_FEATURE_OUTPUT_BOUND | TEMPO_FEATURE_RESET,
        .resolution = 1},
    .initialize = init, .event = react, .advance = advance, .output_bound = intrinsic,
    .next_activity = prediction, .reset = reset
};
static tempo_runtime_config_t config(tempo_time_t end)
{
    return (tempo_runtime_config_t){TEMPO_V2_INIT(tempo_runtime_config_t), .end = end,
        .work_budget = 2, .max_microsteps = 32, .max_payload = 4096, .max_pending = 128, .diagnostic_capacity = 1024};
}
static tempo_conservative_config_t policy_config(void)
{
    return (tempo_conservative_config_t){TEMPO_V2_INIT(tempo_conservative_config_t), .window = 1000000, .stall_limit = 8};
}
static void timing(tempo_time_t delay, bool reverse, bool known, bool cycle, unsigned repeats)
{
    tempo_federation_spec_t *spec = tempo_spec_new();
    tempo_spec_set_end_time(spec, 2000000);
    uint32_t src, dst;
    if (reverse) {
        tempo_spec_add_participant(spec, "destination", "integrator", &dst);
        tempo_spec_add_participant(spec, "source", "source", &src);
    } else {
        tempo_spec_add_participant(spec, "source", "source", &src);
        tempo_spec_add_participant(spec, "destination", "integrator", &dst);
    }
    tempo_spec_add_port(spec, src, "out", TEMPO_PORT_OUTPUT, TEMPO_TYPE_FLOAT64, 0, NULL);
    tempo_spec_add_port(spec, dst, "in", TEMPO_PORT_INPUT, TEMPO_TYPE_FLOAT64, 0, NULL);
    tempo_connection_config_t conn = {TEMPO_V2_INIT(tempo_connection_config_t), .kind = TEMPO_COMM_EVENT, .delay = delay};
    CHECK_I(tempo_spec_connect(spec, "source.out", "destination.in", &conn, NULL), TEMPO_OK);
    if (cycle) {
        tempo_spec_add_port(spec, src, "in", TEMPO_PORT_INPUT, TEMPO_TYPE_FLOAT64, 0, NULL);
        tempo_spec_add_port(spec, dst, "out", TEMPO_PORT_OUTPUT, TEMPO_TYPE_FLOAT64, 0, NULL);
        conn.delay = 0;
        CHECK_I(tempo_spec_connect(spec, "destination.out", "source.in", &conn, NULL), TEMPO_OK);
    }
    tempo_plan_t *plan = tempo_compile(spec, NULL);
    CHECK(plan != NULL);
    tempo_runtime_config_t cfg = config(2000000);
    tempo_runtime_t *r = tempo_runtime_new(plan, &cfg);
    model source = {.source = 1, .event_time = 300000, .repeats = repeats};
    model destination = {.peer = repeats > 1 ? &source : NULL};
    tempo_adapter_t source_adapter = adapter;
    if (!known) {
        source_adapter.capabilities.features &= ~TEMPO_FEATURE_OUTPUT_BOUND;
        source_adapter.capabilities.features |= TEMPO_FEATURE_KNOWN_ACTIVITY;
    }
    CHECK_I(tempo_runtime_bind(r, src, &source_adapter, &source), TEMPO_OK);
    CHECK_I(tempo_runtime_bind(r, dst, &adapter, &destination), TEMPO_OK);
    tempo_conservative_config_t policy = policy_config();
    int rc = tempo_runtime_start(r, tempo_conservative_policy(), &policy);
    if (cycle && !known) {
        CHECK_I(rc, TEMPO_ERR_UNSUPPORTED);
        CHECK(strstr(tempo_runtime_error(r), "zero-lookahead") != NULL);
    } else {
        CHECK_I(rc, TEMPO_OK);
        for (unsigned repeat = 0; repeat < 2; repeat++) {
            rc = tempo_runtime_run(r);
            if (rc < 0) fprintf(stderr, "runtime: %s\n", tempo_runtime_error(r));
            CHECK_I(rc, TEMPO_COMPLETE);
            CHECK_U64(destination.delivered, 300000 + delay);
            CHECK_U64(destination.deliveries, repeats);
            CHECK_F(destination.integral, 1700000 - delay, 0.5);
            CHECK_U64(tempo_runtime_committed_count(r), repeats);
            const tempo_message_t *m = tempo_runtime_committed_event(r, 0);
            if (m) {
                CHECK_U64(m->receive.time, 300000 + delay);
                CHECK_U64(m->receive.microstep, delay ? 0 : 1);
                CHECK(m->origin_sequence != 0); CHECK(m->epoch != 0);
            }
            if (!cycle && delay == 200000) {
                size_t count=0; bool queued=false, covered=false;
                const tempo_observation_t *observations=tempo_runtime_observations(r,&count);
                for (size_t i=0;i<count;i++) {
                    const tempo_observation_t *o=&observations[i];
                    if (o->kind==TEMPO_OBS_GRANT_INPUT && o->participant==dst && o->trial==m->instance) {
                        CHECK_U64(o->tag.time,500000); queued=true;
                    }
                    if (o->kind==TEMPO_OBS_CHANNEL_BOUND && o->participant==dst && o->instance==m->origin_sequence)
                        covered=true;
                }
                CHECK(queued); CHECK(covered);
            }
            if (!repeat) CHECK_I(tempo_runtime_reset(r), TEMPO_OK);
        }
    }
    tempo_runtime_free(r); tempo_plan_free(plan); tempo_spec_free(spec);
}
static void causality_cases(void)
{
    tempo_time_t delays[] = {0, 200000, 1000000};
    for (unsigned reverse = 0; reverse < 2; reverse++)
        for (unsigned known = 0; known < 2; known++) {
            for (unsigned i = 0; i < 3; i++) timing(delays[i], reverse, known, false, 1);
            timing(0, reverse, known, true, 1);
        }
}
static void open_boundary_collects_all_equal_arrivals(void)
{
    /* Separate advances emit at the SAME production tag. The first return
     * leaves it open; no consumer reaction may run before the second effect. */
    timing(200000, false, false, false, 2);
    timing(200000, true, false, false, 2);
}
static void coverage_and_equality(void)
{
    tempo_stream_t *stream = tempo_stream_new(7, 42, 8);
    tempo_channel_t *channel = tempo_channel_new(stream, 6);
    tempo_bound_t offered = {.tag = {8,0,0}, .known = 1, .phase = TEMPO_PRE_EVENT,
                             .epoch = 7, .covered_sequence = 2}, effective;
    CHECK_I(tempo_channel_offer(channel, &offered), TEMPO_OK);
    CHECK_I(tempo_channel_effective(channel, &effective), TEMPO_OK);
    CHECK(!effective.known); /* Faster control must not hide delayed data. */
    CHECK_I(tempo_stream_receive(stream, 7, 2), TEMPO_OK);
    CHECK_U64(tempo_stream_prefix(stream), 0);
    tempo_channel_effective(channel, &effective); CHECK(!effective.known);
    CHECK_I(tempo_channel_validate(channel, 7, 1, tempo_tag(5,0)), TEMPO_OK);
    CHECK_I(tempo_stream_receive(stream, 7, 1), TEMPO_OK);
    CHECK_U64(tempo_stream_prefix(stream), 2);
    tempo_channel_effective(channel, &effective);
    CHECK(!tempo_bound_closes(&effective, tempo_tag(8,0)));
    CHECK_I(tempo_channel_validate(channel, 7, 3, tempo_tag(8,0)), TEMPO_OK);
    CHECK_I(tempo_channel_validate(channel, 7, 3, tempo_tag(7,0)), TEMPO_ERR_TIME_REGRESSION);
    offered.phase = TEMPO_CLOSED_BOUNDARY; offered.covered_sequence = 3;
    CHECK_I(tempo_channel_offer(channel, &offered), TEMPO_OK);
    tempo_channel_effective(channel, &effective);
    CHECK(!tempo_bound_closes(&effective, tempo_tag(8,0)));
    CHECK_I(tempo_stream_receive(stream, 7, 3), TEMPO_OK);
    tempo_channel_effective(channel, &effective);
    CHECK(tempo_bound_closes(&effective, tempo_tag(8,0)));
    CHECK_I(tempo_channel_validate(channel, 7, 4, tempo_tag(8,0)), TEMPO_ERR_TIME_REGRESSION);
    CHECK_I(tempo_channel_offer(channel, &offered), TEMPO_COORD_DUPLICATE);
    CHECK_I(tempo_stream_receive(stream, 7, 2), TEMPO_COORD_DUPLICATE);
    CHECK_I(tempo_stream_receive(stream, 6, 4), TEMPO_COORD_STALE);
    offered.epoch = 6; CHECK_I(tempo_channel_offer(channel, &offered), TEMPO_COORD_STALE);
    offered.epoch = 7; offered.tag.time = 7;
    CHECK_I(tempo_channel_offer(channel, &offered), TEMPO_ERR_TIME_REGRESSION);
    CHECK(strstr(tempo_channel_error(channel), "origin 42") != NULL);
    tempo_channel_free(channel); tempo_stream_free(stream);
    stream = tempo_stream_new(9, 42, 8);
    channel = tempo_channel_new(stream, 6);
    offered = (tempo_bound_t){.tag = {8,0,0}, .known = 1, .epoch = 9, .covered_sequence = 2};
    CHECK_I(tempo_channel_offer(channel, &offered), TEMPO_OK);
    offered.tag.time = 10; offered.covered_sequence = 4;
    CHECK_I(tempo_channel_offer(channel, &offered), TEMPO_OK);
    /* Latest report covers sequence 3, but the older promise forbids its tag. */
    CHECK_I(tempo_channel_validate(channel, 9, 3, tempo_tag(7,0)), TEMPO_ERR_TIME_REGRESSION);
    CHECK_I(tempo_channel_validate(channel, 9, 3, tempo_tag(8,0)), TEMPO_OK);
    tempo_channel_free(channel); tempo_stream_free(stream);
}
static int fixed_bound(void *context, tempo_runtime_t *r, uint32_t id, tempo_bound_t *out)
{
    if (id == *(uint32_t *)context) {
        *out = (tempo_bound_t){.known = 1, .tag = {8000000, 0, 0}, .phase = TEMPO_PRE_EVENT};
        return TEMPO_OK;
    }
    return tempo_runtime_activity_bound(r, id, out);
}
static void separate_time_fields_and_failures(void)
{
    for (unsigned mode = 0; mode < 4; mode++) {
        tempo_federation_spec_t *spec = tempo_spec_new();
        tempo_spec_set_end_time(spec, 10000000);
        uint32_t upstream, worker;
        tempo_spec_add_participant(spec, "upstream", "model", &upstream);
        tempo_spec_add_participant(spec, "worker", "model", &worker);
        tempo_spec_add_port(spec, upstream, "out", TEMPO_PORT_OUTPUT, TEMPO_TYPE_FLOAT64, 0, NULL);
        tempo_spec_add_port(spec, worker, "in", TEMPO_PORT_INPUT, TEMPO_TYPE_FLOAT64, 0, NULL);
        tempo_connection_config_t conn = {TEMPO_V2_INIT(tempo_connection_config_t), .kind = TEMPO_COMM_EVENT};
        tempo_spec_connect(spec, "upstream.out", "worker.in", &conn, NULL);
        tempo_plan_t *plan = tempo_compile(spec, NULL);
        tempo_runtime_config_t cfg = config(10000000);
        tempo_runtime_t *r = tempo_runtime_new(plan, &cfg);
        model models[2] = {{.source = 1, .event_time = 8000000}, {.source = 1, .event_time = 7300000}};
        if (mode == 3) models[0].event_time = 300000; /* Deliberately break advertised 8 ms bound. */
        models[1].overshoot = mode == 1; models[1].blocked = mode == 2;
        for (unsigned i = 0; i < 2; i++) CHECK_I(tempo_runtime_bind(r, i, &adapter, &models[i]), TEMPO_OK);
        tempo_bound_provider_t provider = {TEMPO_V2_INIT(tempo_bound_provider_t),
            .name = "test_declared", .context = &upstream, .production = fixed_bound};
        tempo_conservative_config_t policy = policy_config(); policy.provider = &provider;
        CHECK_I(tempo_runtime_start(r, tempo_conservative_policy(), &policy), TEMPO_OK);
        tempo_time_request_t request = {.request_id = 42, .desired = {10000000,0,0}};
        CHECK_I(tempo_runtime_request(r, worker, &request), TEMPO_OK);
        tempo_time_grant_t grant;
        CHECK_I(tempo_runtime_grant(r, worker, &grant), TEMPO_OK);
        CHECK_U64(grant.allowed.time, 8000000);
        tempo_step_result_t result;
        int rc = tempo_runtime_advance(r, worker, &grant, &result);
        if (mode == 3) {
            CHECK_I(rc, TEMPO_PROGRESSED);
            request.request_id = 1;
            CHECK_I(tempo_runtime_request(r, upstream, &request), TEMPO_OK);
            CHECK_I(tempo_runtime_grant(r, upstream, &grant), TEMPO_OK);
            CHECK_I(tempo_runtime_advance(r, upstream, &grant, &result), TEMPO_ERR_TIME_REGRESSION);
            CHECK(strstr(tempo_runtime_error(r), "violates an irrevocable bound") != NULL);
        } else if (mode == 1) {
            CHECK_I(rc, TEMPO_ERR_PARTICIPANT);
            CHECK(strstr(tempo_runtime_error(r), "violated request 42") != NULL);
        } else if (mode == 2) CHECK_I(rc, TEMPO_WAITING);
        else {
            CHECK_I(rc, TEMPO_PROGRESSED);
            tempo_progress_state_t clock;
            CHECK_I(tempo_runtime_clocks(r, worker, &clock), TEMPO_OK);
            CHECK_U64(clock.requested.desired.time, 10000000);
            CHECK_U64(clock.granted.allowed.time, 8000000);
            CHECK_U64(clock.reached.reached.time, 7300000);
            CHECK_U64(clock.reached.request_id, 42);
            size_t count=0; unsigned proof=0;
            const tempo_observation_t *observations=tempo_runtime_observations(r,&count);
            for (size_t i=0;i<count;i++) {
                const tempo_observation_t *o=&observations[i];
                if (o->participant!=worker || o->instance!=42) continue;
                if (o->kind==TEMPO_OBS_GRANT_CHANNEL) {
                    CHECK_U64(o->trial,0); CHECK_U64(o->tag.time,8000000);
                    CHECK_U64(o->tag.microstep,1); CHECK_F(o->value,TEMPO_PRE_EVENT,0); proof|=1;
                } else if (o->kind==TEMPO_OBS_GRANT) {
                    CHECK_U64(o->tag.time,8000000); CHECK_F(o->value,grant.phase,0); proof|=2;
                } else if (o->kind==TEMPO_OBS_REACHED) {
                    CHECK_U64(o->tag.time,7300000); CHECK_F(o->value,result.phase,0); proof|=4;
                } else if (o->kind==TEMPO_OBS_STOP) {
                    CHECK_F(o->value,TEMPO_EVENT,0); proof|=8;
                } else if (o->kind==TEMPO_OBS_GRANT_LIMIT) {
                    CHECK_U64(o->tag.time,10000000); proof|=16;
                }
            }
            CHECK_U64(proof,31);
            request.request_id = 41;
            CHECK_I(tempo_runtime_request(r, worker, &request), TEMPO_COORD_STALE);
            CHECK_I(tempo_runtime_clocks(r, worker, &clock), TEMPO_OK);
            CHECK_U64(clock.requested.request_id, 42);
        }
        tempo_runtime_free(r); tempo_plan_free(plan); tempo_spec_free(spec);
    }
}
static void impossible_wait_is_not_completion(void)
{
    tempo_federation_spec_t *spec = tempo_spec_new();
    tempo_spec_set_end_time(spec, 10);
    tempo_spec_add_participant(spec, "blocked", "model", NULL);
    tempo_plan_t *plan = tempo_compile(spec, NULL);
    tempo_runtime_config_t cfg = config(10);
    tempo_runtime_t *r = tempo_runtime_new(plan, &cfg);
    model m = {.blocked = 1};
    CHECK_I(tempo_runtime_bind(r, 0, &adapter, &m), TEMPO_OK);
    tempo_conservative_config_t policy = policy_config();
    CHECK_I(tempo_runtime_start(r, tempo_conservative_policy(), &policy), TEMPO_OK);
    CHECK_I(tempo_runtime_run(r), TEMPO_ERR_STATE);
    CHECK(strstr(tempo_runtime_error(r), "blocked at 0:0") != NULL);
    CHECK(tempo_runtime_statistics(r).advances <= policy.stall_limit);
    tempo_runtime_free(r); tempo_plan_free(plan); tempo_spec_free(spec);
}
int main(void)
{
    RUN(causality_cases);
    RUN(coverage_and_equality);
    RUN(open_boundary_collects_all_equal_arrivals);
    RUN(impossible_wait_is_not_completion);
    RUN(separate_time_fields_and_failures);
    return TEST_RESULT();
}
