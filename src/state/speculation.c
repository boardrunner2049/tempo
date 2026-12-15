#include "../runtime/runtime_internal.h"
#include <math.h>
struct tempo_execution {
    tempo_runtime_t *owner;
    tempo_execution_t *next;
    tempo_checkpoint_t *checkpoint;
    tempo_message_t *input, **effects;
    tempo_model_result_t *result;
    size_t count, bytes;
    uint64_t serial;
    tempo_execution_state_t state;
};
struct tempo_speculation {
    tempo_speculation_config_t cfg;
    tempo_execution_t *records;
    uint32_t count;
    uint64_t serial;
    tempo_tag_t frontier;
};
uint64_t tempo__execution_serial(const tempo_execution_t *e) { return e?e->serial:0; }
static bool idle(const tempo_runtime_t *r)
{ return r && r->speculation && r->started && !r->in_callback && !r->executing && !r->trial && !r->scope; }
static int budget(tempo_runtime_t *r,size_t bytes)
{
    if (bytes>UINT64_MAX-r->stats.state_bytes || r->stats.state_bytes+bytes>r->speculation->cfg.max_bytes)
        return tempo__runtime_fail(r,TEMPO_ERR_OVERFLOW,"speculative history memory budget exhausted; commitment unchanged");
    return TEMPO_OK;
}
static void account(tempo_runtime_t *r,size_t bytes)
{
    r->stats.state_bytes+=bytes;
    if(r->stats.state_bytes>r->stats.state_peak) r->stats.state_peak=r->stats.state_bytes;
}
static void release(tempo_execution_t *e)
{
    tempo_runtime_t *r=e->owner; tempo_execution_t **link=&r->speculation->records;
    while(*link && *link!=e) link=&(*link)->next;
    if(!*link) return;
    *link=e->next; r->speculation->count--;
    tempo_checkpoint_release(e->checkpoint);
    for(size_t i=0;i<e->count;i++) free(e->effects[i]);
    r->stats.state_bytes-=e->bytes;
    free(e->effects); free(e->input); free(e->result); free(e);
}
void tempo__speculation_free(tempo_runtime_t *r)
{
    if(!r->speculation) return;
    while(r->speculation->records) release(r->speculation->records);
    r->stats.state_bytes-=sizeof(*r->speculation);
    free(r->speculation); r->speculation=NULL;
}
int tempo_speculation_enable(tempo_runtime_t *r,const tempo_speculation_config_t *cfg)
{
    if(!r || !cfg || cfg->abi_version!=TEMPO_ABI_V2 || cfg->struct_size!=sizeof(*cfg) ||
        !cfg->max_records || cfg->max_records>1048576 || cfg->_reserved || cfg->max_bytes<sizeof(tempo_speculation_t)) return TEMPO_ERR_INVALID_ARG;
    if(r->failure) return r->failure;
    if(r->in_callback || r->speculation || r->trial || r->scope || r->coordinated || r->periodic || r->hybrid || r->n_committed || r->composition_parent || r->n_event_directors)
        return TEMPO_ERR_STATE;
    uint64_t need=TEMPO_FEATURE_EVENT|TEMPO_FEATURE_REGISTERED_WORK|TEMPO_FEATURE_RESTORE_COMPLETE|TEMPO_FEATURE_REPLAYABLE|TEMPO_FEATURE_STAGED_EFFECTS;
    for(uint32_t i=0;i<r->plan->n_parts;i++) {
        tempo_runtime_part_t *p=&r->parts[i];
        if(!p->initialized || (p->caps.features&need)!=need || p->adapter.advance || p->event_child)
            return tempo__runtime_fail(r,TEMPO_ERR_UNSUPPORTED,"speculative event LP '%s' requires registered replayable restorable event-only state and staged effects",p->ctx.name);
    }
    for(uint32_t i=0;i<r->plan->n_routes;i++) if(r->plan->exchange[i].kind!=TEMPO_COMM_EVENT)
        return tempo__runtime_fail(r,TEMPO_ERR_UNSUPPORTED,"speculation connection %u is not exact event communication",i);
    if(r->stats.state_bytes>cfg->max_bytes-sizeof(tempo_speculation_t)) return TEMPO_ERR_OVERFLOW;
    int enabled=tempo_runtime_enable_results(r); if(enabled<0) return enabled;
    tempo_speculation_t *s=calloc(1,sizeof(*s)); if(!s) return TEMPO_ERR_NO_MEMORY;
    s->cfg=*cfg; s->frontier=tempo_tag(r->cfg.start,0); r->speculation=s; account(r,sizeof(*s)); return TEMPO_OK;
}
int tempo_speculation_take_initial(tempo_runtime_t *r,tempo_message_t **out)
{
    if(!out) return TEMPO_ERR_INVALID_ARG;
    *out=NULL; if(!idle(r)) return TEMPO_ERR_STATE;
    if(r->failure) return r->failure;
    tempo_delivery_t d; if(!tempo__dq_pop(&r->queue,&d)) return TEMPO_WAITING;
    *out=d.record; return TEMPO_OK;
}
void tempo_message_release(tempo_message_t *m) { free(m); }
static int validate(tempo_runtime_t *r,const tempo_message_t *m)
{
    if(!m || m->destination>=r->plan->n_parts) return TEMPO_ERR_INVALID_ARG;
    tempo_runtime_part_t *p=&r->parts[m->destination];
    if(!m->instance || (m->source!=TEMPO_ID_ANY && m->source>=r->plan->n_parts) || m->epoch!=r->epoch || m->receive.time==TEMPO_TIME_NEVER || m->receive.time<r->cfg.start ||
        m->destination_port>=p->ctx.n_inputs || tempo_tag_cmp(m->receive,m->order.tag) ||
        tempo_tag_cmp(m->production,m->receive)>0 || m->order.destination!=p->stable_id || m->order.port!=m->destination_port ||
        (m->flags&~(TEMPO_MESSAGE_TIMER|TEMPO_MESSAGE_PROVISIONAL))) return TEMPO_ERR_PARTICIPANT;
    const tempo_port_desc_t *port=&p->ctx.input_desc[m->destination_port];
    const tempo_payload_t *v=&m->value;
    if(v->type!=port->type) return TEMPO_ERR_TYPE_MISMATCH;
    if(v->type==TEMPO_TYPE_BYTES) {
        if(v->size>port->max_bytes || v->size>r->cfg.max_payload || (v->size && !v->bytes)) return TEMPO_ERR_OVERFLOW;
    } else if(v->size || v->bytes || (v->type==TEMPO_TYPE_FLOAT64 && !isfinite(v->scalar.f64)) ||
        (v->type==TEMPO_TYPE_FLOAT32 && !isfinite(v->scalar.f32))) return TEMPO_ERR_PARTICIPANT;
    if(m->receive.microstep>r->cfg.max_microsteps) return TEMPO_ERR_NON_CONVERGENT;
    if(m->receive.time>=r->execution_limit) return TEMPO_WAITING;
    if(tempo_tag_cmp(m->receive,r->speculation->frontier)<0) return tempo__runtime_fail(r,TEMPO_ERR_TIME_REGRESSION,
        "speculative input %llu at %llu:%u precedes committed frontier %llu:%u",(unsigned long long)m->instance,
        (unsigned long long)m->receive.time,m->receive.microstep,(unsigned long long)r->speculation->frontier.time,r->speculation->frontier.microstep);
    for(tempo_execution_t *e=r->speculation->records;e;e=e->next)
        if(e->state!=TEMPO_EXECUTION_UNDONE && e->input->destination==m->destination && tempo_semantic_key_compare(&m->order,&e->input->order)<=0)
            return TEMPO_ERR_TIME_REGRESSION;
    return TEMPO_OK;
}
int tempo_speculation_execute(tempo_runtime_t *r,const tempo_message_t *m,tempo_execution_t **out)
{
    if(!out) return TEMPO_ERR_INVALID_ARG;
    *out=NULL; if(!idle(r)) return TEMPO_ERR_STATE;
    if(r->failure) return r->failure;
    int rc=validate(r,m); if(rc!=TEMPO_OK) return rc;
    tempo_speculation_t *s=r->speculation;
    if(s->count==s->cfg.max_records || s->serial==UINT64_MAX) return tempo__runtime_fail(r,TEMPO_ERR_OVERFLOW,"speculative record limit exhausted; commitment unchanged");
    size_t bytes=sizeof(tempo_execution_t)+sizeof(*m)+m->value.size;
    if((rc=budget(r,bytes))<0) return rc;
    tempo_execution_t *e=calloc(1,sizeof(*e)); tempo_message_t *reaction=tempo__message_copy(m);
    if(!e || !reaction) { free(e); free(reaction); return TEMPO_ERR_NO_MEMORY; }
    e->input=tempo__message_copy(m);
    if(!e->input) { free(e); free(reaction); return TEMPO_ERR_NO_MEMORY; }
    e->owner=r; e->bytes=bytes; e->serial=++s->serial; e->next=s->records; s->records=e; s->count++; account(r,bytes);
    rc=tempo_participant_save(r,m->destination,&e->checkpoint);
    if(rc==TEMPO_OK) rc=budget(r,0);
    if(rc<0) { free(reaction); release(e); return rc; }
    r->executing=e; rc=tempo__runtime_react(r,reaction); r->executing=NULL;
    if(rc<0) { release(e); return rc; }
    e->input->flags|=TEMPO_MESSAGE_PROVISIONAL; e->input->trial=e->serial;
    *out=e; return TEMPO_OK;
}
int tempo__speculation_capture(tempo_runtime_t *r)
{
    tempo_execution_t *e=r->executing; size_t bytes=(size_t)r->n_effects*sizeof(*e->effects)+tempo__result_bytes(r->callback_result);
    for(uint32_t i=0;i<r->n_effects;i++) {
        size_t n=sizeof(tempo_message_t)+(size_t)r->effects[i]->value.size;
        if(n>SIZE_MAX-bytes) return TEMPO_ERR_OVERFLOW;
        bytes+=n;
    }
    int rc=budget(r,bytes); if(rc<0) { tempo__runtime_clear_effects(r); return rc; }
    e->effects=r->n_effects?calloc(r->n_effects,sizeof(*e->effects)):NULL;
    if(r->n_effects && !e->effects) { tempo__runtime_clear_effects(r); return TEMPO_ERR_NO_MEMORY; }
    for(uint32_t i=0;i<r->n_effects;i++) {
        tempo_message_t *m=r->effects[i]; tempo_runtime_part_t *p=&r->parts[m->source];
        if(p->origin_sequence==UINT64_MAX) { tempo__runtime_clear_effects(r); return TEMPO_ERR_OVERFLOW; }
        m->origin_sequence=++p->origin_sequence; m->flags|=TEMPO_MESSAGE_PROVISIONAL;
        e->effects[e->count++]=m; r->effects[i]=NULL;
    }
    r->n_effects=0; e->result=r->callback_result; r->callback_result=NULL; e->bytes+=bytes; account(r,bytes); return TEMPO_OK;
}
const tempo_model_result_t *tempo_execution_result(const tempo_execution_t *e) { return e?e->result:NULL; }
const tempo_message_t *tempo_execution_input(const tempo_execution_t *e) { return e?e->input:NULL; }
size_t tempo_execution_effect_count(const tempo_execution_t *e) { return e?e->count:0; }
const tempo_message_t *tempo_execution_effect(const tempo_execution_t *e,size_t i) { return e && i<e->count?e->effects[i]:NULL; }
tempo_execution_state_t tempo_execution_status(const tempo_execution_t *e) { return e?e->state:TEMPO_EXECUTION_UNDONE; }
int tempo_speculation_rollback(tempo_execution_t *target)
{
    if(!target || !idle(target->owner)) return TEMPO_ERR_STATE;
    tempo_runtime_t *r=target->owner;
    if(r->failure) return r->failure;
    if(target->state!=TEMPO_EXECUTION_PROVISIONAL || tempo_tag_cmp(target->input->receive,r->speculation->frontier)<0) return TEMPO_ERR_STATE;
    r->speculation_restore=target->checkpoint;
    int rc=tempo_participant_restore(r,target->checkpoint); r->speculation_restore=NULL;
    if(rc<0) return rc;
    for(tempo_execution_t *e=r->speculation->records;e;e=e->next)
        if(e->state==TEMPO_EXECUTION_PROVISIONAL && e->input->destination==target->input->destination && e->serial>=target->serial) {
            e->state=TEMPO_EXECUTION_UNDONE; tempo_checkpoint_release(e->checkpoint); e->checkpoint=NULL;
        }
    r->finished=false; r->stats.rollbacks++;
    tempo_observation_t o={.kind=TEMPO_OBS_ROLLBACK,.participant=target->input->destination,.tag=target->input->receive,.instance=target->input->instance};
    tempo_runtime_observe(r,&o); return TEMPO_OK;
}
static int order(const void *a,const void *b)
{ return tempo_semantic_key_compare(&(*(tempo_execution_t *const *)a)->input->order,&(*(tempo_execution_t *const *)b)->input->order); }
int tempo_speculation_set_commit_protocol(tempo_runtime_t *r,const tempo_commit_protocol_t *p)
{
    if(!r || !p || p->abi_version!=TEMPO_ABI_V2 || p->struct_size!=sizeof(*p) || !p->commit) return TEMPO_ERR_INVALID_ARG;
    if(r->started || r->speculation || r->commit_protocol.commit) return TEMPO_ERR_STATE;
    r->commit_protocol=*p; return TEMPO_OK;
}
int tempo_speculation_commit(tempo_runtime_t *r,tempo_tag_t frontier)
{
    if(!idle(r)) return TEMPO_ERR_STATE;
    if(r->failure) return r->failure;
    tempo_speculation_t *s=r->speculation;
    if(tempo_tag_cmp(frontier,s->frontier)<0 || (frontier.time==TEMPO_TIME_NEVER && frontier.microstep)) return TEMPO_ERR_INVALID_ARG;
    const tempo_message_t *pending=tempo_runtime_peek(r);
    if(pending && tempo_tag_cmp(pending->receive,frontier)<0) return TEMPO_WAITING;
    uint32_t count=0;
    for(tempo_execution_t *e=s->records;e;e=e->next) {
        if(e->state==TEMPO_EXECUTION_UNDONE) return TEMPO_ERR_STATE;
        if(e->state==TEMPO_EXECUTION_PROVISIONAL && tempo_tag_cmp(e->input->receive,frontier)<0) count++;
    }
    if(count>UINT32_MAX-r->n_committed) return TEMPO_ERR_OVERFLOW;
    for(uint32_t part=0;part<r->plan->n_parts;part++)
        if(r->parts[part].commit_serial>UINT64_MAX-count) return TEMPO_ERR_OVERFLOW;
    tempo_execution_t **sorted=count?malloc((size_t)count*sizeof(*sorted)):NULL;
    if(count && !sorted) return TEMPO_ERR_NO_MEMORY;
    uint32_t i=0;
    for(tempo_execution_t *e=s->records;e;e=e->next)
        if(e->state==TEMPO_EXECUTION_PROVISIONAL && tempo_tag_cmp(e->input->receive,frontier)<0) sorted[i++]=e;
    if(count) qsort(sorted,count,sizeof(*sorted),order);
    /* A committed assertion terminates the semantic prefix. Never expose later
     * speculative reactions/results merely because the numeric GVT is higher. */
    for(uint32_t j=0;j<count;j++) if(sorted[j]->result && sorted[j]->result->kind==TEMPO_MODEL_ASSERTION) { count=j+1; break; }
    tempo_model_result_t **results=count?calloc(count,sizeof(*results)):NULL;
    if(count && !results) { free(sorted); return TEMPO_ERR_NO_MEMORY; }
    int prepared=tempo__results_reserve(r,count);
    if(prepared<0) { free(results); free(sorted); return prepared; }
    for(uint32_t j=0;j<count;j++) if(sorted[j]->result) {
        results[j]=tempo__result_copy(sorted[j]->result);
        if(!results[j]) { for(uint32_t k=0;k<j;k++) free(results[k]); free(results); free(sorted); return TEMPO_ERR_NO_MEMORY; }
    }
    int rc=TEMPO_RESERVE(&r->committed,&r->cap_committed,r->n_committed+count,tempo_message_t *);
    if(rc<0) { for(uint32_t j=0;j<count;j++) free(results[j]); free(results); free(sorted); return rc; }
    /* Allocate all publication copies before committing any record. */
    for(i=0;i<count;i++) {
        r->committed[r->n_committed+i]=tempo__message_copy(sorted[i]->input);
        if(!r->committed[r->n_committed+i]) {
            while(i) free(r->committed[r->n_committed+--i]);
            for(uint32_t j=0;j<count;j++) free(results[j]);
            free(results); free(sorted); return TEMPO_ERR_NO_MEMORY;
        }
    }
    if(r->commit_protocol.commit && tempo_tag_cmp(frontier,s->frontier)>0) {
        rc=r->commit_protocol.commit(r->commit_protocol.context,frontier);
        if(rc!=TEMPO_OK) {
            for(i=0;i<count;i++) { free(r->committed[r->n_committed+i]); free(results[i]); }
            free(results); free(sorted);
            return tempo__runtime_fail(r,rc<0?rc:TEMPO_ERR_STATE,"distributed commitment round failed");
        }
    }
    for(i=0;i<count;i++) {
        tempo_execution_t *e=sorted[i]; tempo_runtime_part_t *p=&r->parts[e->input->destination];
        r->committed[r->n_committed++]->flags&=~TEMPO_MESSAGE_PROVISIONAL;
        e->state=TEMPO_EXECUTION_COMMITTED;
        tempo_checkpoint_release(e->checkpoint); e->checkpoint=NULL;
        p->clocks.committed=e->input->receive; p->commit_serial++;
        tempo_observation_t o={.kind=TEMPO_OBS_COMMIT,.participant=e->input->destination,.tag=e->input->receive,.instance=e->input->instance};
        tempo_runtime_observe(r,&o);
        if(results[i]) rc=tempo__result_publish(r,results[i]);
    }
    free(results); free(sorted); r->stats.committed+=count; s->frontier=frontier;
    tempo_observation_t o={.kind=TEMPO_OBS_GVT,.participant=TEMPO_ID_ANY,.tag=frontier}; tempo_runtime_observe(r,&o);
    return rc;
}
tempo_tag_t tempo_speculation_frontier(const tempo_runtime_t *r) { return r && r->speculation?r->speculation->frontier:tempo_tag(0,0); }
int tempo_execution_release(tempo_execution_t *e)
{
    if(!e || !idle(e->owner) || e->state==TEMPO_EXECUTION_PROVISIONAL) return TEMPO_ERR_STATE;
    release(e); return TEMPO_OK;
}

int tempo_speculation_memory_limit(tempo_runtime_t *r,uint64_t bytes)
{
    if(!idle(r)) return TEMPO_ERR_STATE;
    if(r->failure) return r->failure;
    if(bytes<r->stats.state_bytes) return TEMPO_ERR_OVERFLOW;
    r->speculation->cfg.max_bytes=bytes; return TEMPO_OK;
}
int tempo_speculation_note_cancellation(tempo_runtime_t *r,const tempo_message_t *m)
{
    if(!idle(r) || !m || m->destination>=r->plan->n_parts) return TEMPO_ERR_INVALID_ARG;
    if(r->failure) return r->failure;
    if(!m->instance || m->epoch!=r->epoch || tempo_tag_cmp(m->receive,m->order.tag)) return TEMPO_ERR_INVALID_ARG;
    if(tempo_tag_cmp(m->receive,r->speculation->frontier)<0) return tempo__runtime_fail(r,TEMPO_ERR_TIME_REGRESSION,
        "speculative cancellation %llu at %llu:%u precedes committed frontier %llu:%u",(unsigned long long)m->instance,
        (unsigned long long)m->receive.time,m->receive.microstep,(unsigned long long)r->speculation->frontier.time,r->speculation->frontier.microstep);
    if(r->stats.cancellations==UINT64_MAX) return TEMPO_ERR_OVERFLOW;
    r->stats.cancellations++;
    tempo_observation_t o={.kind=TEMPO_OBS_CANCEL,.participant=m->destination,.tag=m->receive,.instance=m->instance};
    tempo_runtime_observe(r,&o); return TEMPO_OK;
}
