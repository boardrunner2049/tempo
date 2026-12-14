/* Public-only reference Time Warp policy. No adapter-private state or clocks. */
#include "tempo/timewarp.h"
#include <stdlib.h>
#include <string.h>
#include <stdio.h>
typedef struct receipt receipt;
typedef struct frame frame;
struct receipt {
    receipt *next;
    tempo_message_t *message;
    tempo_execution_t *execution;
    uint32_t frames;
    bool received,canceled,committed;
};
struct frame { frame *next; receipt *entry; uint64_t ready; bool negative; };
typedef struct {
    tempo_runtime_t *runtime;
    tempo_timewarp_config_t cfg;
    tempo_timewarp_stats_t stats;
    uint32_t *order;
    bool *closed;
    tempo_timewarp_delay_t *delays;
    receipt *receipts;
    frame *frames;
    uint32_t n_receipts,n_frames,n_history,cursor,n_parts;
    uint64_t bytes;
    bool imported;
} timewarp;
static int fail(timewarp *s,int code,const char *message)
{ return tempo_runtime_fail(s->runtime,code,message); }
static void statistics(timewarp *s)
{
    uint64_t history=tempo_runtime_statistics(s->runtime).state_bytes;
    s->stats.retained_bytes=s->bytes+history;
    if(s->stats.retained_bytes>s->stats.peak_bytes) s->stats.peak_bytes=s->stats.retained_bytes;
    s->stats.gvt=tempo_speculation_frontier(s->runtime);
    if(s->cfg.statistics) *s->cfg.statistics=s->stats;
}
static int reserve(timewarp *s,size_t bytes)
{
    uint64_t history=tempo_runtime_statistics(s->runtime).state_bytes;
    if(s->bytes>s->cfg.max_bytes || history>s->cfg.max_bytes-s->bytes || bytes>s->cfg.max_bytes-s->bytes-history)
        return fail(s,TEMPO_ERR_OVERFLOW,"Time Warp transport/receipt memory exhausted; commitment unchanged");
    return TEMPO_OK;
}
static size_t message_bytes(const tempo_message_t *m) { return sizeof(*m)+(size_t)m->value.size; }
static tempo_message_t *copy_message(const tempo_message_t *m)
{
    tempo_message_t *copy=malloc(message_bytes(m)); if(!copy) return NULL;
    *copy=*m; copy->value.bytes=NULL;
    if(m->value.size) { copy->value.bytes=(const uint8_t *)(copy+1); memcpy((void *)copy->value.bytes,m->value.bytes,m->value.size); }
    return copy;
}
static receipt *find(timewarp *s,uint64_t instance)
{ for(receipt *e=s->receipts;e;e=e->next) if(e->message->instance==instance) return e; return NULL; }
static uint32_t delay(timewarp *s,const tempo_message_t *m,bool negative)
{
    for(uint32_t i=0;i<s->cfg.delay_count;i++) {
        const tempo_timewarp_delay_t *d=&s->delays[i];
        if(d->negative==(uint32_t)negative && (d->source==TEMPO_ID_ANY || d->source==m->source) &&
            (d->destination==TEMPO_ID_ANY || d->destination==m->destination) &&
            (d->receive.time==TEMPO_TIME_NEVER || !tempo_tag_cmp(d->receive,m->receive))) return d->delay_turns;
    }
    return 0;
}
static int transmit(timewarp *s,receipt *entry,bool negative)
{
    uint32_t copies=1+(negative?s->cfg.duplicate_negative:s->cfg.duplicate_positive);
    if(copies>s->cfg.max_frames-s->n_frames) return fail(s,TEMPO_ERR_OVERFLOW,"Time Warp transport frame limit exhausted");
    uint32_t hold=delay(s,entry->message,negative);
    if(s->stats.turns>UINT64_MAX-hold) return fail(s,TEMPO_ERR_OVERFLOW,"Time Warp transport turn overflow");
    int rc=reserve(s,(size_t)copies*sizeof(frame)); if(rc<0) return rc;
    for(uint32_t i=0;i<copies;i++) {
        frame *f=calloc(1,sizeof(*f)); if(!f) return fail(s,TEMPO_ERR_NO_MEMORY,"cannot allocate local Time Warp frame");
        f->entry=entry; f->negative=negative; f->ready=s->stats.turns+hold;
        f->next=s->frames; s->frames=f; s->n_frames++; entry->frames++; s->bytes+=sizeof(*f);
    }
    statistics(s); return TEMPO_OK;
}
static int send_positive(timewarp *s,const tempo_message_t *m)
{
    if(find(s,m->instance)) return fail(s,TEMPO_ERR_STATE,"Time Warp attempted to reuse a transmission instance");
    if(s->n_receipts==s->cfg.max_records) return fail(s,TEMPO_ERR_OVERFLOW,"Time Warp receipt retention limit exhausted");
    size_t bytes=sizeof(receipt)+message_bytes(m); int rc=reserve(s,bytes); if(rc<0) return rc;
    receipt *e=calloc(1,sizeof(*e)); if(!e) return TEMPO_ERR_NO_MEMORY;
    e->message=copy_message(m); if(!e->message) { free(e); return TEMPO_ERR_NO_MEMORY; }
    e->next=s->receipts; s->receipts=e; s->n_receipts++; s->bytes+=bytes;
    return transmit(s,e,false);
}
/* Atomically undo one LP suffix and enqueue ALL aggressive cancellations. The
 * history service leaves receipt knowledge untouched. No adapter recursion. */
static int rollback(timewarp *s,receipt *target)
{
    int rc=tempo_speculation_rollback(target->execution); if(rc<0) return rc;
    for(receipt *e=s->receipts;e;e=e->next) {
        if(!e->execution || tempo_execution_status(e->execution)!=TEMPO_EXECUTION_UNDONE) continue;
        size_t n=tempo_execution_effect_count(e->execution);
        for(size_t i=0;i<n;i++) {
            const tempo_message_t *m=tempo_execution_effect(e->execution,i); receipt *sent=find(s,m->instance);
            if(!sent) return fail(s,TEMPO_ERR_STATE,"Time Warp lost an uncommitted output receipt");
            if((rc=transmit(s,sent,true))<0) return rc;
        }
        rc=tempo_execution_release(e->execution); if(rc<0) return rc;
        e->execution=NULL; s->n_history--;
    }
    return TEMPO_OK;
}
static int finished_input(timewarp *s,const tempo_message_t *m)
{
    char error[320]; tempo_progress_state_t clock;
    int rc=tempo_runtime_clocks(s->runtime,m->destination,&clock); if(rc<0) return rc;
    snprintf(error,sizeof(error),"Time Warp LP '%s': input %llu at %llu:%u after committed FINISHED at %llu:%u",
        tempo_plan_participant_name(tempo_runtime_plan(s->runtime),m->destination),(unsigned long long)m->instance,
        (unsigned long long)m->receive.time,m->receive.microstep,(unsigned long long)clock.committed.time,clock.committed.microstep);
    return fail(s,TEMPO_ERR_PARTICIPANT,error);
}
static int receive(timewarp *s,frame *f)
{
    receipt *e=f->entry; const tempo_message_t *m=e->message;
    if(f->negative) {
        s->stats.negative_frames++;
        if(e->canceled) { s->stats.duplicates++; return TEMPO_OK; }
        if(e->committed || tempo_tag_cmp(m->receive,tempo_speculation_frontier(s->runtime))<0) {
            char error[256]; tempo_tag_t gvt=tempo_speculation_frontier(s->runtime);
            snprintf(error,sizeof(error),"Time Warp cancellation %llu at %llu:%u precedes committed frontier %llu:%u",
                (unsigned long long)m->instance,(unsigned long long)m->receive.time,m->receive.microstep,(unsigned long long)gvt.time,gvt.microstep);
            return fail(s,TEMPO_ERR_TIME_REGRESSION,error);
        }
        e->canceled=true; s->stats.cancellations++;
        if(!e->received) s->stats.anti_before_positive++;
        int rc=tempo_speculation_note_cancellation(s->runtime,m); if(rc<0) return rc;
        return e->execution?rollback(s,e):TEMPO_OK;
    }
    s->stats.positive_frames++;
    if(e->received) { s->stats.duplicates++; return TEMPO_OK; }
    e->received=true;
    if(s->closed[m->destination] && !e->canceled && m->receive.time<tempo_runtime_limit(s->runtime))
        return finished_input(s,m);
    if(e->canceled) return TEMPO_OK;
    if(tempo_tag_cmp(m->receive,tempo_speculation_frontier(s->runtime))<0) {
        char error[256]; tempo_tag_t gvt=tempo_speculation_frontier(s->runtime);
        snprintf(error,sizeof(error),"Time Warp positive %llu at %llu:%u precedes committed frontier %llu:%u",
            (unsigned long long)m->instance,(unsigned long long)m->receive.time,m->receive.microstep,(unsigned long long)gvt.time,gvt.microstep);
        return fail(s,TEMPO_ERR_TIME_REGRESSION,error);
    }
    receipt *target=NULL;
    for(receipt *p=s->receipts;p;p=p->next) if(p->execution && p->message->destination==m->destination &&
        tempo_semantic_key_compare(&p->message->order,&m->order)>0 &&
        (!target || tempo_semantic_key_compare(&p->message->order,&target->message->order)<0)) target=p;
    return target?rollback(s,target):TEMPO_OK;
}
static int receive_one(timewarp *s,bool *worked)
{
    frame **chosen=NULL;
    for(frame **link=&s->frames;*link;link=&(*link)->next) {
        frame *f=*link; if(f->ready>s->stats.turns) continue;
        if(!chosen || (f->negative && !(*chosen)->negative) ||
            (f->negative==(*chosen)->negative && (!s->cfg.reverse_delivery || !(s->stats.turns&1)))) chosen=link;
    }
    if(!chosen) return TEMPO_OK;
    frame *f=*chosen; *chosen=f->next; s->n_frames--; f->entry->frames--; s->bytes-=sizeof(*f);
    int rc=receive(s,f); free(f); *worked=true; return rc;
}
/* Stop between atomic callbacks. Initial input is completely imported first.
 * Every unfinished input and ALL held/queued positive/negative copies contribute.
 * Undo is atomic; generated anti-messages enter frames before this calculation.
 * External ingress is closed at start, and every autonomous timer is an effect.
 * This calculation is valid only in this single-process registered-event profile. */
static int commit(timewarp *s)
{
    tempo_time_t limit=tempo_runtime_limit(s->runtime);
    tempo_tag_t gvt=tempo_tag(limit<tempo_runtime_configuration(s->runtime).end?limit:TEMPO_TIME_NEVER,0);
    for(frame *f=s->frames;f;f=f->next) if(tempo_tag_cmp(f->entry->message->receive,gvt)<0) gvt=f->entry->message->receive;
    for(receipt *e=s->receipts;e;e=e->next)
        if(e->received && !e->canceled && !e->committed && !e->execution && tempo_tag_cmp(e->message->receive,gvt)<0) gvt=e->message->receive;
    int rc=tempo_speculation_commit(s->runtime,gvt); if(rc!=TEMPO_OK) return rc;
    for(receipt *e=s->receipts;e;e=e->next)
        if(e->execution && tempo_execution_status(e->execution)==TEMPO_EXECUTION_COMMITTED) {
            const tempo_model_result_t *result=tempo_execution_result(e->execution);
            if(result && result->kind==TEMPO_MODEL_FINISHED) s->closed[e->message->destination]=true;
            rc=tempo_execution_release(e->execution); if(rc<0) return rc;
            e->execution=NULL; e->committed=true; s->n_history--;
        }
    /* All possible copies are in frames. With none remaining and a tag below
     * GVT, no valid generating-event rollback can issue another cancellation.
     * There is no external frame injection API; this is explicit retirement. */
    receipt **link=&s->receipts;
    while(*link) {
        receipt *e=*link;
        if(!e->frames && (e->committed || e->canceled) && tempo_tag_cmp(e->message->receive,gvt)<0) {
            *link=e->next; s->n_receipts--; s->bytes-=sizeof(*e)+message_bytes(e->message);
            free(e->message); free(e); s->stats.retired++;
        } else link=&e->next;
    }
    for(receipt *e=s->receipts;e;e=e->next)
        if(s->closed[e->message->destination] && e->received && !e->canceled && !e->committed && !e->execution &&
            e->message->receive.time<tempo_runtime_limit(s->runtime))
            return finished_input(s,e->message);
    statistics(s); return TEMPO_OK;
}
static bool ambiguous(timewarp *s,receipt *e)
{
    for(receipt *p=s->receipts;p;p=p->next)
        if(p!=e && p->received && !p->canceled && !p->committed && !tempo_semantic_key_compare(&p->message->order,&e->message->order)) return true;
    return false;
}
static receipt *next_input(timewarp *s)
{
    for(uint32_t n=0;n<s->n_parts;n++) {
        uint32_t index=(s->cursor+n)%s->n_parts,id=s->order[index]; receipt *best=NULL;
        bool terminal=s->closed[id];
        for(receipt *e=s->receipts;e;e=e->next)
            if(e->message->destination==id && e->execution && tempo_execution_result(e->execution)) terminal=true;
        if(terminal) continue;
        for(receipt *e=s->receipts;e;e=e->next)
            if(e->message->destination==id && e->received && !e->canceled && !e->committed && !e->execution &&
                e->message->receive.time<tempo_runtime_limit(s->runtime) &&
                (!best || tempo_semantic_key_compare(&e->message->order,&best->message->order)<0)) best=e;
        if(!best || ambiguous(s,best)) continue;
        tempo_tag_t gvt=tempo_speculation_frontier(s->runtime);
        if(best->message->receive.time>tempo_time_add(gvt.time,s->cfg.max_lead)) { s->stats.lead_pauses++; continue; }
        s->cursor=(index+1)%s->n_parts; return best;
    }
    return NULL;
}
static int forward(timewarp *s,receipt *e)
{
    int rc=tempo_speculation_memory_limit(s->runtime,s->cfg.max_bytes-s->bytes); if(rc<0) return rc;
    rc=tempo_speculation_execute(s->runtime,e->message,&e->execution);
    if(rc<0) {
        char error[320];
        snprintf(error,sizeof(error),"Time Warp LP '%s' event %llu at %llu:%u: %s",
            tempo_plan_participant_name(tempo_runtime_plan(s->runtime),e->message->destination),
            (unsigned long long)e->message->instance,(unsigned long long)e->message->receive.time,e->message->receive.microstep,tempo_status_str(rc));
        return fail(s,rc,error);
    }
    if(rc!=TEMPO_OK) return rc;
    s->n_history++; s->stats.forward_events++; statistics(s);
    size_t n=tempo_execution_effect_count(e->execution);
    for(size_t i=0;i<n;i++) if((rc=send_positive(s,tempo_execution_effect(e->execution,i)))<0) return rc;
    return TEMPO_OK;
}
static int progress_impl(void *opaque,uint32_t budget)
{
    timewarp *s=opaque; uint32_t forwarded=0;
    for(uint32_t unit=0;unit<budget;unit++) {
        if(s->stats.turns==UINT64_MAX) return TEMPO_ERR_OVERFLOW;
        s->stats.turns++;
        if(!s->imported) {
            tempo_message_t *m=NULL; int rc=tempo_speculation_take_initial(s->runtime,&m);
            if(rc==TEMPO_OK) { rc=send_positive(s,m); tempo_message_release(m); if(rc<0) return rc; continue; }
            if(rc!=TEMPO_WAITING) return rc;
            s->imported=true;
        }
        bool worked=false; int rc=receive_one(s,&worked); if(rc<0) return rc;
        if((rc=commit(s))!=TEMPO_OK) return rc;
        tempo_time_t limit=tempo_runtime_limit(s->runtime);
        if(tempo_tag_cmp(tempo_speculation_frontier(s->runtime),tempo_tag(limit,0))>=0)
            return limit==tempo_runtime_configuration(s->runtime).end?TEMPO_COMPLETE:TEMPO_WAITING;
        if(forwarded<s->cfg.forward_batch) {
            receipt *e=next_input(s);
            if(e) {
                if(s->n_history==s->cfg.max_records) s->stats.history_pauses++;
                else { rc=forward(s,e); if(rc!=TEMPO_OK) return rc; forwarded++; worked=true; }
            }
        }
        statistics(s);
        if(!worked && !s->frames && forwarded<s->cfg.forward_batch)
            return fail(s,TEMPO_ERR_STATE,"Time Warp cannot progress: unresolved semantic collision or speculation/history limit");
    }
    return TEMPO_PROGRESSED;
}
static int progress(void *opaque,uint32_t budget)
{
    timewarp *s=opaque; int rc=progress_impl(s,budget); statistics(s); return rc;
}
static bool valid(const tempo_timewarp_config_t *c)
{
    return c && c->abi_version==TEMPO_ABI_V2 && c->struct_size==sizeof(*c) && c->max_records && c->max_records<=1048576 &&
        c->max_frames && c->max_frames<=1048576 && c->max_bytes>=4096 && c->max_lead && c->max_lead!=TEMPO_TIME_NEVER &&
        c->forward_batch && c->forward_batch<=1048576 && c->duplicate_positive<=8 && c->duplicate_negative<=8 &&
        c->reverse_delivery<=1 && c->delay_count<=1024 && (!c->delay_count || c->delays) && (!c->order_count || c->order);
}
static int describe(const void *opaque,tempo_policy_requirements_t *out)
{
    if(!valid(opaque)) return TEMPO_ERR_CONFIG;
    *out=(tempo_policy_requirements_t){TEMPO_V2_INIT(tempo_policy_requirements_t),
        .participant_features=TEMPO_FEATURE_EVENT|TEMPO_FEATURE_REGISTERED_WORK|TEMPO_FEATURE_RESTORE_COMPLETE|TEMPO_FEATURE_REPLAYABLE|TEMPO_FEATURE_STAGED_EFFECTS,
        .communication_kinds=1u<<TEMPO_COMM_EVENT}; return TEMPO_OK;
}
static int validate(tempo_runtime_t *r,const void *opaque)
{
    const tempo_timewarp_config_t *c=opaque; uint32_t n=tempo_plan_n_participants(tempo_runtime_plan(r));
    if(c->order_count && c->order_count!=n) return tempo_runtime_fail(r,TEMPO_ERR_CONFIG,"Time Warp order must contain every participant exactly once");
    for(uint32_t i=0;i<c->order_count;i++) {
        if(c->order[i]>=n) return TEMPO_ERR_CONFIG;
        for(uint32_t j=0;j<i;j++) if(c->order[j]==c->order[i]) return TEMPO_ERR_CONFIG;
    }
    for(uint32_t i=0;i<c->delay_count;i++) {
        const tempo_timewarp_delay_t *d=&c->delays[i];
        if(d->negative>1 || d->delay_turns>1000000 || (d->source!=TEMPO_ID_ANY && d->source>=n) ||
            (d->destination!=TEMPO_ID_ANY && d->destination>=n)) return TEMPO_ERR_CONFIG;
    }
    return TEMPO_OK;
}
static void clear(timewarp *s)
{
    while(s->frames) { frame *f=s->frames; s->frames=f->next; free(f); }
    /* Runtime reset/free owns remaining execution tokens. Never restore here. */
    while(s->receipts) { receipt *e=s->receipts; s->receipts=e->next; free(e->message); free(e); }
    s->n_frames=s->n_receipts=s->n_history=s->cursor=0; s->imported=false;
    s->bytes=sizeof(*s)+(size_t)s->n_parts*(sizeof(*s->order)+sizeof(*s->closed))+(size_t)s->cfg.delay_count*sizeof(*s->delays);
}
static int enable(timewarp *s)
{
    if(s->bytes>=s->cfg.max_bytes) return TEMPO_ERR_OVERFLOW;
    tempo_speculation_config_t c={TEMPO_V2_INIT(tempo_speculation_config_t),.max_records=s->cfg.max_records,.max_bytes=s->cfg.max_bytes-s->bytes};
    int rc=tempo_speculation_enable(s->runtime,&c); statistics(s); return rc;
}
static int create(tempo_runtime_t *r,const void *opaque,void **out)
{
    const tempo_timewarp_config_t *c=opaque; timewarp *s=calloc(1,sizeof(*s)); if(!s) return TEMPO_ERR_NO_MEMORY;
    *out=s; s->runtime=r; s->cfg=*c; s->n_parts=tempo_plan_n_participants(tempo_runtime_plan(r));
    uint64_t setup=sizeof(*s)+(uint64_t)s->n_parts*(sizeof(*s->order)+sizeof(*s->closed))+(uint64_t)c->delay_count*sizeof(*s->delays);
    if(setup>=c->max_bytes) return tempo_runtime_fail(r,TEMPO_ERR_OVERFLOW,"Time Warp configuration exceeds memory budget");
    s->order=s->n_parts?malloc((size_t)s->n_parts*sizeof(*s->order)):NULL;
    s->closed=s->n_parts?calloc(s->n_parts,sizeof(*s->closed)):NULL;
    s->delays=c->delay_count?malloc((size_t)c->delay_count*sizeof(*s->delays)):NULL;
    if((s->n_parts && (!s->order || !s->closed)) || (c->delay_count && !s->delays)) return TEMPO_ERR_NO_MEMORY;
    for(uint32_t i=0;i<s->n_parts;i++) s->order[i]=c->order_count?c->order[i]:i;
    if(c->delay_count) memcpy(s->delays,c->delays,(size_t)c->delay_count*sizeof(*s->delays));
    clear(s); return enable(s);
}
static int reset(void *opaque)
{ timewarp *s=opaque; clear(s); if(s->n_parts) memset(s->closed,0,s->n_parts*sizeof(*s->closed)); memset(&s->stats,0,sizeof(s->stats)); return enable(s); }
static void destroy(void *opaque)
{ timewarp *s=opaque; if(!s) return; clear(s); free(s->order); free(s->closed); free(s->delays); free(s); }
const tempo_policy_t *tempo_timewarp_policy(void)
{
    static const tempo_policy_t p={TEMPO_V2_INIT(tempo_policy_t),.name="time_warp",.describe_requirements=describe,.validate=validate,
        .create=create,.progress=progress,.reset=reset,.destroy=destroy}; return &p;
}
