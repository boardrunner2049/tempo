#include "tempo/coordination.h"

int tempo_tag_after(tempo_tag_t production, tempo_time_t delay, tempo_tag_t *out)
{
    tempo_time_t t;
    if (!out || production.time == TEMPO_TIME_NEVER || delay == TEMPO_TIME_NEVER)
        return TEMPO_ERR_INVALID_ARG;
    if (!delay) {
        if (production.microstep == UINT32_MAX) return TEMPO_ERR_OVERFLOW;
        *out = tempo_tag(production.time, production.microstep + 1);
    } else {
        t = tempo_time_add(production.time, delay);
        if (t == TEMPO_TIME_NEVER) return TEMPO_ERR_OVERFLOW;
        *out = tempo_tag(t, 0);
    }
    return TEMPO_OK;
}

int tempo_semantic_key_compare(const tempo_semantic_key_t *a, const tempo_semantic_key_t *b)
{
    int c = tempo_tag_cmp(a->tag, b->tag);
    if (c) return c;
    if (a->source != b->source) return a->source < b->source ? -1 : 1;
    if (a->emission != b->emission) return a->emission < b->emission ? -1 : 1;
    if (a->destination != b->destination) return a->destination < b->destination ? -1 : 1;
    if (a->port != b->port) return a->port < b->port ? -1 : 1;
    return 0;
}

bool tempo_bound_closes(const tempo_bound_t *b, tempo_tag_t tag)
{
    int c;
    if (!b || !b->known) return false;
    c = tempo_tag_cmp(b->tag, tag);
    return c > 0 || (c == 0 && b->phase == TEMPO_CLOSED_BOUNDARY);
}
