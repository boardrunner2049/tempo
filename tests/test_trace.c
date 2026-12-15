#include "tempo/trace.h"
#include "tempo_test.h"

#include <stdio.h>

static tempo_trace_t *make(size_t cap, bool overwrite)
{
    tempo_trace_config_t cfg;

    memset(&cfg, 0, sizeof(cfg));
    cfg.capacity = cap;
    cfg.overwrite = overwrite;
    return tempo_trace_new(&cfg);
}

static void emit_n(tempo_trace_t *tr, uint32_t n, uint16_t type)
{
    uint32_t i;

    for (i = 0; i < n; i++)
        tempo_trace_emit(tr, i * 1000, 0, 0, type, TEMPO_EVF_OBSERVE, i, i * 2, 0);
}

static void test_sequence_and_order(void)
{
    tempo_trace_t *tr = make(16, false);
    uint64_t i;

    CHECK(tr != NULL);
    emit_n(tr, 8, TEMPO_EV_USER_EVENT);
    CHECK_U64(tempo_trace_count(tr), 8);
    CHECK_U64(tempo_trace_total(tr), 8);
    CHECK_U64(tempo_trace_dropped(tr), 0);

    /* Sequence numbers are the global ordering guarantee (S26). */
    for (i = 0; i < 8; i++) {
        const tempo_event_t *e = tempo_trace_at(tr, i);
        CHECK(e != NULL);
        if (!e)
            break;
        CHECK_U64(e->hdr.sequence, i);
        CHECK_U64(e->hdr.logical_time, i * 1000);
        CHECK_U64(e->arg0, i);
        CHECK_U64(e->arg1, i * 2);
    }
    CHECK(tempo_trace_at(tr, 8) == NULL);
    tempo_trace_free(tr);
}

static void test_drop_when_full(void)
{
    tempo_trace_t *tr = make(4, false);

    emit_n(tr, 10, TEMPO_EV_USER_EVENT);
    CHECK_U64(tempo_trace_count(tr), 4);
    CHECK_U64(tempo_trace_total(tr), 4);   /* only what was actually stored */
    CHECK_U64(tempo_trace_dropped(tr), 6);
    /* The oldest records are the ones kept. */
    CHECK_U64(tempo_trace_at(tr, 0)->arg0, 0);
    CHECK_U64(tempo_trace_at(tr, 3)->arg0, 3);
    tempo_trace_free(tr);
}

static void test_overwrite_keeps_newest(void)
{
    tempo_trace_t *tr = make(4, true);

    emit_n(tr, 10, TEMPO_EV_USER_EVENT);
    CHECK_U64(tempo_trace_count(tr), 4);
    CHECK_U64(tempo_trace_total(tr), 10);
    CHECK_U64(tempo_trace_dropped(tr), 6);
    /* Reading in emission order must work across the wrap. */
    CHECK_U64(tempo_trace_at(tr, 0)->arg0, 6);
    CHECK_U64(tempo_trace_at(tr, 3)->arg0, 9);
    CHECK_U64(tempo_trace_at(tr, 0)->hdr.sequence, 6);
    tempo_trace_free(tr);
}

static void test_filters(void)
{
    tempo_trace_t *tr = make(64, false);
    uint8_t allow[3] = { 1, 0, 1 };

    /* Only MMIO writes, and only from participants 0 and 2. */
    tempo_trace_set_masks(tr, 1ULL << TEMPO_EV_MMIO_WRITE, 0);
    tempo_trace_set_participant_filter(tr, allow, 3);

    CHECK(tempo_trace_wants(tr, TEMPO_EV_MMIO_WRITE, 0));
    CHECK(!tempo_trace_wants(tr, TEMPO_EV_MMIO_READ, 0));
    CHECK(!tempo_trace_wants(tr, TEMPO_EV_MMIO_WRITE, 1));
    CHECK(tempo_trace_wants(tr, TEMPO_EV_MMIO_WRITE, 2));

    /* A namespace bit gates non-core types. */
    tempo_trace_set_masks(tr, 0, 1u << (TEMPO_EV_NS_FASTDYN >> 8));
    CHECK(tempo_trace_wants(tr, TEMPO_EV_NS_FASTDYN + 3, 0));
    CHECK(!tempo_trace_wants(tr, TEMPO_EV_NS_FMI + 3, 0));

    tempo_trace_set_enabled(tr, false);
    CHECK(!tempo_trace_wants(tr, TEMPO_EV_NS_FASTDYN + 3, 0));
    tempo_trace_free(tr);
}

/* A subscription's value match is the difference between "MMIO writes from
 * this participant" and "MMIO writes to this address". Before it was enforced,
 * the address was silently ignored and a trace came back a thousand times too
 * broad. */
static void test_subscription_value_match(void)
{
    tempo_trace_t *tr = make(64, false);
    tempo_subscription_t sub;
    uint64_t i;

    memset(&sub, 0, sizeof(sub));
    sub.participant_id = TEMPO_ID_ANY;
    sub.type = TEMPO_EV_MMIO_WRITE;
    sub.arg_mask = 0xFFFFFFFFFFFFFFFFULL;
    sub.arg_value = 0x40012000ULL;
    sub.flags = TEMPO_SUB_OBSERVE;

    tempo_trace_set_masks(tr, 1ULL << TEMPO_EV_MMIO_WRITE, 0);
    tempo_trace_set_subscriptions(tr, &sub, 1);

    /* The cheap pre-filter cannot see the value, so it still says yes. */
    CHECK(tempo_trace_wants(tr, TEMPO_EV_MMIO_WRITE, 0));
    /* The precise one is what decides. */
    CHECK(tempo_trace_accepts(tr, TEMPO_EV_MMIO_WRITE, 0, 0x40012000ULL));
    CHECK(!tempo_trace_accepts(tr, TEMPO_EV_MMIO_WRITE, 0, 0x40012004ULL));
    CHECK(!tempo_trace_accepts(tr, TEMPO_EV_MMIO_READ, 0, 0x40012000ULL));

    /* And emit() applies it, so an unwanted record is never stored. */
    for (i = 0; i < 5; i++)
        tempo_trace_emit(tr, i, 0, 0, TEMPO_EV_MMIO_WRITE, TEMPO_EVF_OBSERVE,
                         0, 0x40012000ULL + i * 4, 0);
    CHECK_U64(tempo_trace_count(tr), 1);
    if (tempo_trace_count(tr) == 1)
        CHECK_U64(tempo_trace_at(tr, 0)->arg1, 0x40012000ULL);
    tempo_trace_free(tr);
}

/* An arg_mask of zero means "any value", so a subscription that does not care
 * about the payload behaves exactly as the masks alone did. */
static void test_subscription_without_value_match(void)
{
    tempo_trace_t *tr = make(64, false);
    tempo_subscription_t sub = tempo_subscription_all();

    tempo_trace_set_masks(tr, 1ULL << TEMPO_EV_PORT_WRITE, 0);
    tempo_trace_set_subscriptions(tr, &sub, 1);
    emit_n(tr, 4, TEMPO_EV_PORT_WRITE);
    CHECK_U64(tempo_trace_count(tr), 4);
    tempo_trace_free(tr);
}

/* A subscription that only intervenes is not a request to record anything. */
static void test_non_observing_subscription_records_nothing(void)
{
    tempo_trace_t *tr = make(64, false);
    tempo_subscription_t sub = tempo_subscription_all();

    sub.flags = 0;
    tempo_trace_set_masks(tr, ~0ULL, ~0u);
    tempo_trace_set_subscriptions(tr, &sub, 1);
    emit_n(tr, 4, TEMPO_EV_PORT_WRITE);
    CHECK_U64(tempo_trace_count(tr), 0);
    tempo_trace_free(tr);
}

static void test_emit_returns_the_sequence(void)
{
    tempo_trace_t *tr = make(4, false);

    /* The sequence is what a caller hands on as a later event's cause, so a
     * dropped record has to be distinguishable from record zero. */
    CHECK_U64(tempo_trace_emit(tr, 0, 0, 0, TEMPO_EV_PORT_WRITE,
                               TEMPO_EVF_OBSERVE, 0, 0, 0), 0);
    CHECK_U64(tempo_trace_emit(tr, 1, 0, 0, TEMPO_EV_PORT_WRITE,
                               TEMPO_EVF_OBSERVE, 0, 0, 0), 1);
    emit_n(tr, 2, TEMPO_EV_PORT_WRITE);      /* fills the buffer */
    CHECK_U64(tempo_trace_emit(tr, 9, 0, 0, TEMPO_EV_PORT_WRITE,
                               TEMPO_EVF_OBSERVE, 0, 0, 0),
              TEMPO_SEQUENCE_NONE);
    tempo_trace_free(tr);
}

static void test_wants_tolerates_null(void)
{
    /* An adapter must be able to call this unconditionally. */
    CHECK(!tempo_trace_wants(NULL, TEMPO_EV_MMIO_WRITE, 0));
    tempo_trace_emit(NULL, 0, 0, 0, TEMPO_EV_MMIO_WRITE, 0, 0, 0, 0);
}

static void test_clear(void)
{
    tempo_trace_t *tr = make(8, false);

    emit_n(tr, 5, TEMPO_EV_USER_EVENT);
    tempo_trace_clear(tr);
    CHECK_U64(tempo_trace_count(tr), 0);
    CHECK_U64(tempo_trace_total(tr), 5);
    emit_n(tr, 1, TEMPO_EV_USER_EVENT);
    /* Sequence numbers keep counting; clearing drops records, not history. */
    CHECK_U64(tempo_trace_at(tr, 0)->hdr.sequence, 5);
    tempo_trace_free(tr);
}

static void test_file_roundtrip(void)
{
    tempo_trace_t *tr = make(16, false);
    tempo_trace_file_header_t hdr;
    tempo_event_t rec;
    const char *path = "test_trace.out";
    FILE *f;

    emit_n(tr, 6, TEMPO_EV_PORT_WRITE);
    CHECK_I(tempo_trace_write_file(tr, path), TEMPO_OK);
    tempo_trace_free(tr);

    f = fopen(path, "rb");
    CHECK(f != NULL);
    if (!f)
        return;
    CHECK(fread(&hdr, sizeof(hdr), 1, f) == 1);
    CHECK(memcmp(hdr.magic, TEMPO_TRACE_MAGIC, 8) == 0);
    CHECK_U64(hdr.version, TEMPO_TRACE_VERSION);
    CHECK_U64(hdr.record_size, sizeof(tempo_event_t));
    CHECK_U64(hdr.record_count, 6);
    CHECK(fread(&rec, sizeof(rec), 1, f) == 1);
    CHECK_U64(rec.hdr.sequence, 0);
    CHECK_U64(rec.hdr.type, TEMPO_EV_PORT_WRITE);
    fclose(f);
    remove(path);
}

static void test_record_layout(void)
{
    /* The record is part of the trace file format, so its size is a
     * compatibility promise, not an implementation detail. */
    CHECK_U64(sizeof(tempo_event_header_t), 24);
    CHECK_U64(sizeof(tempo_event_t), 48);
    CHECK_STR(tempo_event_type_str(TEMPO_EV_MMIO_WRITE), "mmio_write");
    CHECK_STR(tempo_event_type_str(TEMPO_EV_NS_FASTDYN + 1), "fastdyn");
    CHECK_STR(tempo_event_type_str(TEMPO_EV_NS_USER + 1), "user");
}

static void test_correlated_buckets(void)
{
    tempo_trace_t *tr=make(32,false);
    tempo_subscription_t subs[]={
        {.participant_id=0,.type=0x101,.flags=TEMPO_SUB_OBSERVE},
        {.participant_id=1,.type=0x102,.flags=TEMPO_SUB_OBSERVE},
        {.participant_id=TEMPO_ID_ANY,.type=0x8101,.arg_mask=0xf0,.arg_value=0xa0,.flags=TEMPO_SUB_OBSERVE}};
    CHECK_I(tempo_trace_configure_subscriptions(tr,subs,3),TEMPO_OK);
    CHECK(tempo_trace_accepts(tr,0x101,0,0));CHECK(tempo_trace_accepts(tr,0x102,1,0));
    CHECK(!tempo_trace_accepts(tr,0x101,1,0));CHECK(!tempo_trace_accepts(tr,0x102,0,0));
    CHECK(!tempo_trace_accepts(tr,0x2101,0,0)); /* namespace mask alias */
    CHECK(!tempo_trace_accepts(tr,0x101,TEMPO_ID_ANY,0));
    CHECK(tempo_trace_accepts(tr,0x8101,TEMPO_ID_ANY,0xa3));CHECK(!tempo_trace_accepts(tr,0x8101,0,0xb3));
    tempo_trace_set_enabled(tr,false);
    CHECK_U64(tempo_trace_emit(tr,0,0,0,0x101,TEMPO_EVF_OBSERVE,0,0,0),TEMPO_SEQUENCE_NONE);
    tempo_trace_set_enabled(tr,true);subs[0].type=65536;
    CHECK_I(tempo_trace_configure_subscriptions(tr,subs,1),TEMPO_ERR_INVALID_ARG);
    CHECK(!tempo_trace_accepts(tr,0,0,0)); /* invalid setup fails closed */
    subs[0].type=1;subs[0].arg_mask=1;subs[0].arg_value=2;
    CHECK_I(tempo_trace_configure_subscriptions(tr,subs,1),TEMPO_ERR_INVALID_ARG);
    subs[0].arg_mask=0;subs[0].flags=TEMPO_SUB_BREAK;
    CHECK_I(tempo_trace_configure_subscriptions(tr,subs,1),TEMPO_ERR_UNSUPPORTED);
    tempo_trace_free(tr);
}
int main(void)
{
    RUN(test_correlated_buckets);
    RUN(test_sequence_and_order);
    RUN(test_drop_when_full);
    RUN(test_overwrite_keeps_newest);
    RUN(test_filters);
    RUN(test_subscription_value_match);
    RUN(test_subscription_without_value_match);
    RUN(test_non_observing_subscription_records_nothing);
    RUN(test_emit_returns_the_sequence);
    RUN(test_wants_tolerates_null);
    RUN(test_clear);
    RUN(test_file_roundtrip);
    RUN(test_record_layout);
    return TEST_RESULT();
}
