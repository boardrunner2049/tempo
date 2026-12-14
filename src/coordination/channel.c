#include "tempo_internal.h"
#include "tempo/coordination.h"
#include <stdio.h>

struct tempo_stream {
    uint64_t epoch, prefix;
    uint32_t origin, window;
    uint8_t *received;
};
struct tempo_channel {
    tempo_stream_t *stream;
    uint32_t connection;
    tempo_bound_t latest, effective;
    tempo_bound_t *pending;
    uint32_t n_pending, capacity;
    char error[256];
};
static int bound_compare(const tempo_bound_t *a, const tempo_bound_t *b)
{
    if (a->known != b->known) return a->known ? 1 : -1;
    if (!a->known) return 0;
    int cmp = tempo_tag_cmp(a->tag, b->tag);
    if (cmp) return cmp;
    return (int)a->phase - (int)b->phase;
}
tempo_stream_t *tempo_stream_new(uint64_t epoch, uint32_t origin, uint32_t window)
{
    if (!epoch || !window) return NULL;
    tempo_stream_t *s = calloc(1, sizeof(*s));
    if (!s) return NULL;
    s->received = calloc(window, 1);
    if (!s->received) { free(s); return NULL; }
    s->epoch = epoch; s->origin = origin; s->window = window;
    return s;
}
void tempo_stream_free(tempo_stream_t *s) { if (s) { free(s->received); free(s); } }
int tempo_stream_seen(const tempo_stream_t *s, uint64_t epoch, uint64_t sequence)
{
    if (!s || !sequence) return TEMPO_ERR_INVALID_ARG;
    if (epoch != s->epoch) return TEMPO_COORD_STALE;
    if (sequence <= s->prefix) return TEMPO_COORD_DUPLICATE;
    if (sequence - s->prefix > s->window) return TEMPO_ERR_OVERFLOW;
    return s->received[sequence % s->window] ? TEMPO_COORD_DUPLICATE : TEMPO_OK;
}
int tempo_stream_receive(tempo_stream_t *s, uint64_t epoch, uint64_t sequence)
{
    int rc = tempo_stream_seen(s, epoch, sequence);
    if (rc != TEMPO_OK) return rc;
    s->received[sequence % s->window] = 1;
    while (s->prefix != UINT64_MAX && s->received[(s->prefix + 1) % s->window]) {
        s->prefix++;
        s->received[s->prefix % s->window] = 0;
    }
    return TEMPO_OK;
}
uint64_t tempo_stream_prefix(const tempo_stream_t *s) { return s ? s->prefix : 0; }
tempo_channel_t *tempo_channel_new(tempo_stream_t *s, uint32_t connection)
{
    if (!s) return NULL;
    tempo_channel_t *c = calloc(1, sizeof(*c));
    if (c) { c->stream = s; c->connection = connection; }
    return c;
}
void tempo_channel_free(tempo_channel_t *c) { if (c) { free(c->pending); free(c); } }
int tempo_channel_effective(tempo_channel_t *c, tempo_bound_t *out)
{
    if (!c || !out) return TEMPO_ERR_INVALID_ARG;
    uint32_t used = 0;
    while (used < c->n_pending && c->pending[used].covered_sequence <= c->stream->prefix) {
        c->effective = c->pending[used++];
    }
    if (used) {
        c->n_pending -= used;
        memmove(c->pending, c->pending + used, (size_t)c->n_pending * sizeof(*c->pending));
    }
    *out = c->effective;
    return TEMPO_OK;
}
int tempo_channel_offer(tempo_channel_t *c, const tempo_bound_t *bound)
{
    if (!c || !bound || bound->known > 1 ||
        (bound->phase != TEMPO_PRE_EVENT && bound->phase != TEMPO_CLOSED_BOUNDARY)) return TEMPO_ERR_INVALID_ARG;
    if (bound->epoch != c->stream->epoch) return TEMPO_COORD_STALE;
    int cmp = bound_compare(bound, &c->latest);
    if (cmp < 0 || bound->covered_sequence < c->latest.covered_sequence) {
        snprintf(c->error, sizeof(c->error), "connection %u origin %u: irrevocable bound/coverage regressed", c->connection, c->stream->origin);
        return TEMPO_ERR_TIME_REGRESSION;
    }
    if (!cmp && bound->covered_sequence == c->latest.covered_sequence) return TEMPO_COORD_DUPLICATE;
    tempo_bound_t ignored;
    tempo_channel_effective(c, &ignored);
    if (c->n_pending >= c->stream->window ||
        (bound->covered_sequence > c->stream->prefix && bound->covered_sequence - c->stream->prefix > c->stream->window)) {
        snprintf(c->error, sizeof(c->error), "connection %u: bound coverage exceeds receive window", c->connection);
        return TEMPO_ERR_OVERFLOW;
    }
    int rc = TEMPO_RESERVE(&c->pending, &c->capacity, c->n_pending + 1, tempo_bound_t);
    if (rc < 0) return rc;
    c->pending[c->n_pending++] = *bound; c->latest = *bound;
    return TEMPO_OK;
}
int tempo_channel_validate(const tempo_channel_t *c, uint64_t epoch, uint64_t seq, tempo_tag_t tag)
{
    if (!c || !seq || tag.time == TEMPO_TIME_NEVER) return TEMPO_ERR_INVALID_ARG;
    if (epoch != c->stream->epoch) return TEMPO_COORD_STALE;
    /* A later watermark must not erase an earlier irrevocable promise. Data
     * covered by the latest report may still have been sent AFTER an older
     * report and must respect that older bound. Effective history can be
     * reclaimed only once the receipt prefix makes older instances duplicates. */
    if (seq > c->effective.covered_sequence && tempo_bound_closes(&c->effective, tag))
        return TEMPO_ERR_TIME_REGRESSION;
    for (uint32_t i = 0; i < c->n_pending; i++)
        if (seq > c->pending[i].covered_sequence && tempo_bound_closes(&c->pending[i], tag))
            return TEMPO_ERR_TIME_REGRESSION;
    if (seq > c->latest.covered_sequence && tempo_bound_closes(&c->latest, tag))
        return TEMPO_ERR_TIME_REGRESSION;
    return TEMPO_OK;
}
const char *tempo_channel_error(const tempo_channel_t *c) { return c ? c->error : "invalid channel"; }
