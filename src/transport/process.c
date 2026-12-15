#define _POSIX_C_SOURCE 200809L
#include "tempo/process.h"
#include "tempo/request_ledger.h"
#include "tempo/speculation.h"
#include "bytes.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
typedef enum { REG,CAPS,IDLE,INIT_CAPS,OUTPUT,BOUND,COMPLETION,NEXT_REQUEST,FINISHED_REPLY,CLOSING,CLOSED,STATE_REPLY } phase;
typedef enum { OP_NONE,OP_INIT,OP_EVENT,OP_ADVANCE,OP_CLOSE,OP_STATE } operation;
typedef struct remote {
    struct tempo_process *owner;
    uint32_t participant,endpoint;
    phase phase;
    operation operation;
    tempo_capabilities_v2_t caps;
    tempo_request_ledger_t *ledger;
    const tempo_adapter_context_t *ctx;
    tempo_bound_t bound,candidate_bound;
    tempo_step_result_t result;
    bool *values_seen;
    tempo_tag_t value_tag,expected_tag;
    uint32_t n_values;
    uint64_t operation_id,event_id,local_request;
    uint64_t snapshot_id,snapshot_bytes;
    uint8_t state_payload[12];
    uint32_t state_size;
    tempo_wire_type_t state_type;
    bool bound_to_runtime,admitted,has_request,pending_accept,got_bound,done,finished;
} remote;
struct tempo_process {
    tempo_runtime_t *runtime;
    tempo_wire_peer_t *peer;
    tempo_process_config_t cfg;
    remote *workers,*active;
    uint32_t count;
    uint64_t sequence;
    bool binding,closed,timewarp;
    tempo_process_observation_t *observations;
    uint32_t observation_capacity,n_observations;
    uint64_t observations_dropped;
    int failure;
    char error[768];
};
static void observe(tempo_process_t *c,const remote *w,const tempo_wire_message_t *m,
                    tempo_process_trace_direction_t direction)
{
    if(!c->observation_capacity) return;
    if(c->n_observations==c->observation_capacity) {
        if(c->observations_dropped!=UINT64_MAX) c->observations_dropped++;
        return;
    }
    tempo_process_observation_t *o=&c->observations[c->n_observations++];
    *o=(tempo_process_observation_t){TEMPO_V2_INIT(tempo_process_observation_t),
        .direction=direction,.type=m->type,.source=m->source,.destination=m->destination,
        .origin=m->origin,.participant=w?w->participant:TEMPO_ID_ANY,.payload_size=m->payload_size,
        .epoch=m->epoch,.sequence=m->sequence,.covered_sequence=m->covered_sequence,.request_id=m->request_id,
        .runtime_request_id=w && w->operation==OP_ADVANCE && m->type!=TEMPO_WIRE_TIME_REQUEST &&
            m->request_id==w->operation_id?w->local_request:0};
}
static uint64_t millis(void)
{ struct timespec t; clock_gettime(CLOCK_MONOTONIC,&t); return (uint64_t)t.tv_sec*1000+(uint64_t)t.tv_nsec/1000000; }
static int fail(tempo_process_t *c,remote *w,int code,const char *message)
{
    if (!c->failure) {
        c->failure=code<0?code:TEMPO_ERR_STATE;
        snprintf(c->error,sizeof(c->error),"process authority %u worker %u participant '%s' operation %llu: %s",c->cfg.authority,
            w?w->endpoint:TEMPO_ID_ANY,w?tempo_plan_participant_name(tempo_runtime_plan(c->runtime),w->participant):"transport",
            (unsigned long long)(w?w->operation_id:0),message);
        tempo_runtime_fail(c->runtime,c->failure,c->error);
    }
    return c->failure;
}
static remote *find(tempo_process_t *c,uint32_t endpoint)
{
    uint32_t lo=0,hi=c->count;
    while(lo<hi) { uint32_t mid=lo+(hi-lo)/2; if(c->workers[mid].endpoint<endpoint) lo=mid+1; else hi=mid; }
    return lo<c->count && c->workers[lo].endpoint==endpoint?&c->workers[lo]:NULL;
}
static int settle(tempo_process_t *c)
{
    for(uint32_t i=0;i<c->count;i++) {
        remote *w=&c->workers[i]; if(!w->pending_accept) continue;
        tempo_progress_state_t clock; int rc=tempo_runtime_clocks(c->runtime,w->participant,&clock);
        if(rc<0) return fail(c,w,rc,"cannot inspect accepted runtime result");
        if(clock.reached.request_id!=w->local_request) continue; /* parent callback still active */
        if(tempo_tag_cmp(clock.reached.reached,w->result.reached) || clock.reached.phase!=w->result.phase || clock.reached.reason!=w->result.reason)
            return fail(c,w,TEMPO_ERR_STATE,"runtime and worker accepted results disagree");
        rc=tempo_request_ledger_accept(w->ledger,w->result.request_id);
        if(rc!=TEMPO_OK) return fail(c,w,rc,tempo_request_ledger_error(w->ledger));
        w->pending_accept=false;
    }
    return TEMPO_OK;
}
static int account(tempo_process_t *c,remote *w,const tempo_wire_frame_t *f)
{
    int rc=tempo_request_ledger_account(w->ledger,f);
    return rc==TEMPO_OK?rc:fail(c,w,rc,tempo_request_ledger_error(w->ledger));
}
static int publish(tempo_process_t *c,remote *w,const tempo_wire_frame_t *f)
{
    if(c->active!=w || !w->ctx) return fail(c,w,TEMPO_ERR_STATE,"effects outside active adapter operation");
    tempo_wire_effects_t *batch=NULL;
    int rc=w->operation==OP_ADVANCE?tempo_request_ledger_prepare_outputs(w->ledger,f,c->cfg.max_effects,&batch):
        tempo_wire_unpack_effects(f,c->cfg.max_effects,&batch);
    if(rc<0) return fail(c,w,rc,"invalid worker output batch/grant coverage");
    for(uint32_t i=0;i<tempo_wire_effects_count(batch);i++) {
        tempo_worker_effect_t e; rc=tempo_wire_effect_at(batch,i,&e); if(rc<0) break;
        if(e.kind==TEMPO_WORKER_VALUE) {
            if(e.port>=w->ctx->n_outputs || w->values_seen[e.port] || e.value.type!=w->ctx->output_desc[e.port].type ||
                (w->n_values && tempo_tag_cmp(e.production,w->value_tag))) { rc=TEMPO_ERR_PARTICIPANT; break; }
            tempo_slot_t *slot=&w->ctx->outputs[e.port];
            if(e.value.size>slot->capacity) { rc=TEMPO_ERR_OVERFLOW; break; }
            memcpy(&slot->scalar,&e.value.scalar,sizeof(slot->scalar)); slot->len=e.value.size;
            if(e.value.size) memcpy(slot->bytes,e.value.bytes,e.value.size);
            w->values_seen[e.port]=true; w->n_values++; w->value_tag=e.production;
        } else rc=e.kind==TEMPO_WORKER_EMIT?tempo_emit(w->ctx,e.port,e.production,&e.value):
            tempo_schedule_at(w->ctx,e.port,e.production,e.receive,&e.value);
        if(rc<0) break;
    }
    tempo_wire_effects_free(batch);
    if(rc==TEMPO_OK && w->n_values!=w->ctx->n_outputs) rc=TEMPO_ERR_PARTICIPANT;
    if(rc<0) return fail(c,w,rc,"runtime rejected worker effects");
    rc=w->operation==OP_ADVANCE?tempo_request_ledger_registered(w->ledger,tempo_wire_message(f)->sequence):account(c,w,f);
    return rc<0?fail(c,w,rc,tempo_request_ledger_error(w->ledger)):TEMPO_OK;
}
static int received(tempo_process_t *c,tempo_wire_frame_t *frame)
{
    const tempo_wire_message_t *m=tempo_wire_message(frame);
    remote *w=find(c,m->origin);
    observe(c,w,m,TEMPO_PROCESS_RECEIVE);
    if (m->epoch<c->cfg.epoch) return TEMPO_OK;
    if(!w) return fail(c,NULL,TEMPO_ERR_STATE,"frame has an unmapped worker origin");
    int rc=tempo_request_ledger_probe(w->ledger,frame);
    if(rc==TEMPO_COORD_DUPLICATE || rc==TEMPO_COORD_STALE) return TEMPO_OK;
    if(rc!=TEMPO_OK) return fail(c,w,rc,tempo_request_ledger_error(w->ledger));
    if(m->sequence!=tempo_request_ledger_prefix(w->ledger)+1 || m->covered_sequence!=m->sequence-1)
        return fail(c,w,TEMPO_ERR_STATE,"worker stream sequence/coverage is not contiguous");
    if(m->type==TEMPO_WIRE_FAILURE) {
        char reason[512];
        if(m->payload_size<4) return fail(c,w,TEMPO_ERR_IO,"malformed worker FAILURE");
        int code=(int32_t)get32(m->payload); uint32_t n=m->payload_size-4; if(n>=sizeof(reason)) n=sizeof(reason)-1;
        memcpy(reason,m->payload+4,n); reason[n]=0; return fail(c,w,code<0?code:TEMPO_ERR_PARTICIPANT,reason);
    }
    if(w->phase==REG) {
        if(m->type!=TEMPO_WIRE_REGISTER || m->request_id || m->payload_size!=8 || get32(m->payload)!=w->participant || get32(m->payload+4)!=(c->timewarp?3u:2u))
            return fail(c,w,TEMPO_ERR_CONFIG,"REGISTER does not match provisioned participant/profile");
        if((rc=account(c,w,frame))<0) return rc;
        w->phase=CAPS; return TEMPO_OK;
    }
    if(w->phase==CAPS || w->phase==INIT_CAPS) {
        uint64_t expected=w->phase==CAPS?0:w->operation_id; tempo_capabilities_v2_t caps;
        if(m->type!=TEMPO_WIRE_CAPABILITIES || m->request_id!=expected || tempo_wire_unpack_capabilities(frame,&caps)<0)
            return fail(c,w,TEMPO_ERR_STATE,"expected matching worker CAPABILITIES");
        uint64_t allowed=TEMPO_FEATURE_EVENT|TEMPO_FEATURE_REGISTERED_WORK|TEMPO_FEATURE_PRE_EVENT|TEMPO_FEATURE_VARIABLE_STEP|
            TEMPO_FEATURE_EARLY_RETURN|TEMPO_FEATURE_REPLAYABLE|TEMPO_FEATURE_STAGED_EFFECTS|TEMPO_FEATURE_OUTPUT_BOUND;
        if(c->timewarp) allowed|=TEMPO_FEATURE_RESTORE_COMPLETE;
        if(c->timewarp && ((caps.features&(TEMPO_FEATURE_EVENT|TEMPO_FEATURE_REGISTERED_WORK|TEMPO_FEATURE_RESTORE_COMPLETE|TEMPO_FEATURE_REPLAYABLE|TEMPO_FEATURE_STAGED_EFFECTS))!=(TEMPO_FEATURE_EVENT|TEMPO_FEATURE_REGISTERED_WORK|TEMPO_FEATURE_RESTORE_COMPLETE|TEMPO_FEATURE_REPLAYABLE|TEMPO_FEATURE_STAGED_EFFECTS) || (caps.features&TEMPO_FEATURE_VARIABLE_STEP) || caps.fixed_step))
            return fail(c,w,TEMPO_ERR_UNSUPPORTED,"distributed Time Warp worker lacks complete registered event-only restoration/replay");
        if(caps.features&~allowed || caps.period || caps.phase) return fail(c,w,TEMPO_ERR_UNSUPPORTED,"capabilities exceed selected leaf transport profile");
        if(w->phase==INIT_CAPS && (caps.features&~w->caps.features)) return fail(c,w,TEMPO_ERR_PARTICIPANT,"actual capabilities expand offered features");
        if((rc=account(c,w,frame))<0) return rc;
        bool offered=w->phase==CAPS; w->caps=caps; w->phase=offered?IDLE:OUTPUT; w->admitted=true; return TEMPO_OK;
    }
    if(w->phase==NEXT_REQUEST) {
        if(m->type!=TEMPO_WIRE_TIME_REQUEST || w->pending_accept) return fail(c,w,TEMPO_ERR_STATE,"new worker request before runtime acceptance");
        rc=tempo_request_ledger_request(w->ledger,frame);
        if(rc!=TEMPO_OK) return fail(c,w,rc,tempo_request_ledger_error(w->ledger));
        tempo_time_request_t request;
        if(tempo_request_ledger_pending(w->ledger,&request)!=TEMPO_OK ||
            request.desired.time!=tempo_runtime_configuration(c->runtime).end || request.desired.microstep)
            return fail(c,w,TEMPO_ERR_STATE,"worker request differs from provisioned end boundary");
        w->has_request=true; w->phase=IDLE; return TEMPO_OK;
    }
    if(w->phase==FINISHED_REPLY) {
        if(m->type!=TEMPO_WIRE_FINISHED || m->request_id!=w->operation_id || m->payload_size)
            return fail(c,w,TEMPO_ERR_STATE,"expected matching FINISHED");
        if((rc=account(c,w,frame))<0) return rc;
        w->phase=IDLE; return TEMPO_OK;
    }
    if(w->phase==CLOSING) {
        if(m->type!=TEMPO_WIRE_SHUTDOWN || m->request_id!=w->operation_id || m->payload_size)
            return fail(c,w,TEMPO_ERR_STATE,"expected matching shutdown reply");
        if((rc=account(c,w,frame))<0) return rc;
        w->phase=CLOSED; return TEMPO_OK;
    }
    if(m->request_id!=w->operation_id) return fail(c,w,TEMPO_ERR_STATE,"response does not match active operation ID");
    if(w->phase==STATE_REPLY) {
        if(w->state_type==TEMPO_WIRE_TW_SAVE) {
            if(m->type!=TEMPO_WIRE_TW_STATE || m->payload_size!=16 || !get64(m->payload))
                return fail(c,w,TEMPO_ERR_IO,"invalid checkpoint token response");
            w->snapshot_id=get64(m->payload); w->snapshot_bytes=get64(m->payload+8);
        } else if(m->type!=TEMPO_WIRE_TW_ACK || m->payload_size!=w->state_size || memcmp(m->payload,w->state_payload,w->state_size))
            return fail(c,w,TEMPO_ERR_STATE,"state/commit acknowledgment differs from requested token/frontier");
        if((rc=account(c,w,frame))<0) return rc;
        w->done=true; w->phase=IDLE; return TEMPO_OK;
    }
    if(w->phase==OUTPUT) {
        if(m->type!=TEMPO_WIRE_OUTPUT_BATCH) return fail(c,w,TEMPO_ERR_STATE,"expected OUTPUT_BATCH before progress");
        if((rc=publish(c,w,frame))<0) return rc;
        w->phase=BOUND; return TEMPO_OK;
    }
    if(w->phase==BOUND && m->type==TEMPO_WIRE_BOUND_UPDATE) {
        if(tempo_wire_unpack_bound(frame,&w->candidate_bound)<0) return fail(c,w,TEMPO_ERR_IO,"malformed intrinsic bound");
        if(w->candidate_bound.covered_sequence>tempo_request_ledger_prefix(w->ledger)) return fail(c,w,TEMPO_ERR_STATE,"bound precedes covered effects");
        if((rc=account(c,w,frame))<0) return rc;
        w->got_bound=true; w->phase=COMPLETION; return TEMPO_OK;
    }
    if((w->phase==COMPLETION || w->phase==BOUND) && w->operation==OP_ADVANCE && m->type==TEMPO_WIRE_REACHED) {
        tempo_step_result_t result;
        if(tempo_wire_unpack_reached(frame,&result)<0 || (!w->got_bound && result.reason!=TEMPO_FINISHED))
            return fail(c,w,TEMPO_ERR_STATE,"REACHED lacks a valid preceding intrinsic bound");
        rc=tempo_request_ledger_reached(w->ledger,frame);
        if(rc!=TEMPO_OK || tempo_request_ledger_ready(w->ledger,&result)!=TEMPO_OK) return fail(c,w,rc<0?rc:TEMPO_ERR_STATE,"completion lacks registered effect coverage");
        if(w->n_values && tempo_tag_cmp(w->value_tag,result.reached)) return fail(c,w,TEMPO_ERR_PARTICIPANT,"candidate values differ from reached boundary");
        w->result=result; w->pending_accept=true; w->has_request=false; w->finished=result.reason==TEMPO_FINISHED;
        if(w->got_bound) w->bound=w->candidate_bound;
        w->phase=w->finished?FINISHED_REPLY:(result.reached.time<tempo_runtime_configuration(c->runtime).end?NEXT_REQUEST:IDLE);
        w->done=true; return TEMPO_OK;
    }
    if(w->phase==COMPLETION && (w->operation==OP_INIT || w->operation==OP_EVENT) && m->type==TEMPO_WIRE_READY && !m->payload_size) {
        if(w->n_values && tempo_tag_cmp(w->value_tag,w->expected_tag)) return fail(c,w,TEMPO_ERR_PARTICIPANT,"candidate values differ from event/initialization boundary");
        if((rc=account(c,w,frame))<0) return rc;
        w->bound=w->candidate_bound; w->done=true;
        w->phase=w->operation==OP_INIT && ((w->caps.features&TEMPO_FEATURE_VARIABLE_STEP)||w->caps.fixed_step)?NEXT_REQUEST:IDLE;
        return TEMPO_OK;
    }
    return fail(c,w,TEMPO_ERR_STATE,"unexpected worker response for current session phase");
}
static int pump(tempo_process_t *c)
{
    if(c->failure) return c->failure;
    if(settle(c)<0) return c->failure;
    int rc=tempo_wire_flush(c->peer,c->cfg.io_budget);
    if(rc<0) return fail(c,c->active,rc,tempo_wire_peer_error(c->peer));
    tempo_wire_frame_t *frame=NULL; rc=tempo_wire_receive(c->peer,c->cfg.io_budget,&frame);
    if(rc==TEMPO_COMPLETE) return fail(c,c->active,TEMPO_ERR_IO,"broker/worker EOF during outstanding operation");
    if(rc<0) return fail(c,c->active,rc,tempo_wire_peer_error(c->peer));
    if(rc==TEMPO_PROGRESSED) { rc=received(c,frame); tempo_wire_frame_free(frame); return rc<0?rc:TEMPO_PROGRESSED; }
    return TEMPO_WAITING;
}
static bool ready(tempo_process_t *c,remote *w,int kind)
{
    if(kind==0) { for(uint32_t i=0;i<c->count;i++) if(!c->workers[i].admitted) return false; return true; }
    if(kind==1) return w->done;
    if(kind==2) return w->phase==IDLE && !w->pending_accept;
    return w->phase==CLOSED;
}
static int wait_for(tempo_process_t *c,remote *w,int kind)
{
    uint64_t start=millis();
    for(;;) {
        if(c->failure) return c->failure;
        if(settle(c)<0) return c->failure;
        if(ready(c,w,kind)) return TEMPO_OK;
        if(millis()-start>=c->cfg.timeout_ms) return fail(c,w,TEMPO_ERR_IO,"wall-clock timeout waiting for worker operation/coverage");
        int rc=pump(c); if(rc<0) return rc;
        if(rc==TEMPO_WAITING) { struct timespec pause={.tv_nsec=100000}; nanosleep(&pause,NULL); }
    }
}
static tempo_wire_message_t envelope(tempo_process_t *c,uint32_t endpoint,tempo_wire_type_t type,uint64_t id)
{
    return (tempo_wire_message_t){TEMPO_V2_INIT(tempo_wire_message_t),.type=type,.source=c->cfg.authority,.origin=c->cfg.authority,
        .destination=endpoint,.epoch=c->cfg.epoch,.sequence=c->sequence+1,.request_id=id};
}
static int send(tempo_process_t *c,remote *w,tempo_wire_frame_t *frame)
{
    tempo_wire_message_t message={0};
    if(c->observation_capacity) message=*tempo_wire_message(frame);
    int rc=tempo_wire_send(c->peer,frame);
    if(rc<0) { tempo_wire_frame_free(frame); return fail(c,w,rc,"authority command exceeds stream queue or transport failed"); }
    observe(c,w,&message,TEMPO_PROCESS_SEND);
    c->sequence++; return TEMPO_OK;
}
static int raw(tempo_process_t *c,remote *w,uint32_t endpoint,tempo_wire_type_t type,uint64_t id,const uint8_t *bytes,uint32_t size)
{
    tempo_wire_message_t m=envelope(c,endpoint,type,id); m.payload=bytes; m.payload_size=size; tempo_wire_frame_t *f=NULL;
    int rc=tempo_wire_encode(&m,c->cfg.max_payload,&f); return rc<0?fail(c,w,rc,"cannot encode authority command"):send(c,w,f);
}
static void begin(remote *w,operation op,uint64_t id,phase stage)
{
    w->operation=op; w->operation_id=id; w->phase=stage; w->done=w->got_bound=false; w->owner->active=w; w->n_values=0;
    uint32_t n=tempo_plan_n_outputs(tempo_runtime_plan(w->owner->runtime),w->participant);
    if(n) memset(w->values_seen,0,n*sizeof(*w->values_seen));
}
static int initialize(void *self,const tempo_adapter_context_t *ctx,tempo_capabilities_v2_t *actual)
{
    remote *w=self; tempo_process_t *c=w->owner; w->ctx=ctx;
    tempo_runtime_config_t cfg=tempo_runtime_configuration(c->runtime); uint8_t payload[16]; put64(payload,cfg.start); put64(payload+8,cfg.end);
    w->expected_tag=ctx->start; begin(w,OP_INIT,1,INIT_CAPS); int rc=raw(c,w,w->endpoint,TEMPO_WIRE_INITIALIZE,1,payload,sizeof(payload));
    if(rc==TEMPO_OK) rc=wait_for(c,w,1);
    if(rc==TEMPO_OK) *actual=w->caps;
    c->active=NULL; return rc;
}
static int advance(void *self,const tempo_time_grant_t *grant,tempo_step_result_t *out)
{
    remote *w=self; tempo_process_t *c=w->owner; c->active=w;
    int rc=wait_for(c,w,2); if(rc<0) goto done;
    if(!w->has_request || w->finished) { rc=fail(c,w,TEMPO_ERR_STATE,"no live worker request for runtime grant"); goto done; }
    tempo_time_request_t request; rc=tempo_request_ledger_pending(w->ledger,&request); if(rc!=TEMPO_OK) { rc=fail(c,w,rc,"worker request is not covered"); goto done; }
    tempo_time_grant_t wire_grant=*grant; wire_grant.request_id=request.request_id;
    tempo_progress_state_t clock; tempo_runtime_clocks(c->runtime,w->participant,&clock);
    rc=tempo_request_ledger_authorize(w->ledger,clock.reached.reached,&wire_grant); if(rc!=TEMPO_OK) { rc=fail(c,w,rc,tempo_request_ledger_error(w->ledger)); goto done; }
    w->local_request=grant->request_id; begin(w,OP_ADVANCE,request.request_id,OUTPUT);
    tempo_wire_message_t m=envelope(c,w->endpoint,TEMPO_WIRE_TIME_GRANT,request.request_id); tempo_wire_frame_t *frame=NULL;
    rc=tempo_wire_pack_grant(&m,&wire_grant,c->cfg.max_payload,&frame);
    if(rc==TEMPO_OK) rc=send(c,w,frame); else rc=fail(c,w,rc,"cannot encode runtime grant");
    if(rc==TEMPO_OK) rc=wait_for(c,w,1);
    if(rc==TEMPO_OK) { *out=w->result; out->request_id=grant->request_id; }
done:
    c->active=NULL; return rc;
}
static int event(void *self,const tempo_message_t *input)
{
    remote *w=self; tempo_process_t *c=w->owner; c->active=w;
    int rc=wait_for(c,w,2); if(rc<0) goto done;
    if(w->event_id==UINT64_MAX) { rc=fail(c,w,TEMPO_ERR_OVERFLOW,"event operation ID exhausted"); goto done; }
    w->expected_tag=input->receive; begin(w,OP_EVENT,++w->event_id,OUTPUT);
    tempo_wire_message_t m=envelope(c,w->endpoint,c->timewarp?TEMPO_WIRE_TW_EVENT:TEMPO_WIRE_EVENT,w->operation_id); tempo_wire_frame_t *frame=NULL;
    rc=tempo_wire_pack_event(&m,input,c->cfg.max_payload,&frame);
    if(rc==TEMPO_OK) rc=send(c,w,frame); else rc=fail(c,w,rc,"cannot encode exact runtime event");
    if(rc==TEMPO_OK) rc=wait_for(c,w,1);
done:
    c->active=NULL; return rc;
}
typedef struct { remote *worker; uint64_t id; } remote_snapshot;
static int state_operation(remote *w,tempo_wire_type_t type,const uint8_t *data,uint32_t size)
{
    tempo_process_t *c=w->owner;
    if(c->closed || c->failure) return c->failure?c->failure:TEMPO_ERR_STATE;
    int rc=wait_for(c,w,2); if(rc<0) return rc;
    if(w->event_id==UINT64_MAX || size>sizeof(w->state_payload)) return fail(c,w,TEMPO_ERR_OVERFLOW,"state operation identity/size exhausted");
    w->state_type=type; w->state_size=size;
    if(size) memcpy(w->state_payload,data,size);
    begin(w,OP_STATE,++w->event_id,STATE_REPLY);
    rc=raw(c,w,w->endpoint,type,w->operation_id,data,size);
    if(rc==TEMPO_OK) rc=wait_for(c,w,1);
    c->active=NULL; return rc;
}
static int save_state(void *self,void **token,size_t *bytes)
{
    remote *w=self; *token=NULL; *bytes=0;
    remote_snapshot *s=malloc(sizeof(*s)); if(!s) return TEMPO_ERR_NO_MEMORY;
    int rc=state_operation(w,TEMPO_WIRE_TW_SAVE,NULL,0);
    if(rc!=TEMPO_OK) { free(s); return rc; }
    if(w->snapshot_bytes>SIZE_MAX-sizeof(*s)) { free(s); return fail(w->owner,w,TEMPO_ERR_OVERFLOW,"remote checkpoint size overflow"); }
    *s=(remote_snapshot){w,w->snapshot_id}; *bytes=(size_t)w->snapshot_bytes+sizeof(*s); *token=s; return TEMPO_OK;
}
static int restore_state(void *self,const void *token)
{
    remote *w=self; const remote_snapshot *s=token;
    if(!s || s->worker!=w) return TEMPO_ERR_STATE;
    uint8_t payload[8]; put64(payload,s->id);
    return state_operation(w,TEMPO_WIRE_TW_RESTORE,payload,sizeof(payload));
}
static void release_state(void *self,void *token)
{
    remote *w=self; remote_snapshot *s=token;
    if(!s) return;
    if(s->worker==w && !w->owner->failure && !w->owner->closed) {
        uint8_t payload[8]; put64(payload,s->id);
        state_operation(w,TEMPO_WIRE_TW_RELEASE,payload,sizeof(payload));
    }
    free(s);
}
static int distributed_commit(void *context,tempo_tag_t frontier)
{
    tempo_process_t *c=context;
    if(!c->timewarp || c->active || c->closed) return TEMPO_ERR_STATE;
    uint8_t payload[12]; put64(payload,frontier.time); put32(payload+8,frontier.microstep);
    /* No forward callback can run during this barrier. Every prior callback has
     * returned its complete output prefix, validated by received(). PREPARE
     * freezes every worker, then COMMIT records the identical global frontier.
     * No local result is published until ALL decision acknowledgments arrive. */
    for(unsigned round=0;round<2;round++) for(uint32_t i=0;i<c->count;i++) {
        int rc=state_operation(&c->workers[i],round?TEMPO_WIRE_TW_COMMIT:TEMPO_WIRE_TW_PREPARE,payload,sizeof(payload));
        if(rc!=TEMPO_OK) return rc;
    }
    return TEMPO_OK;
}
int tempo_process_enable_timewarp(tempo_process_t *c)
{
    if(!c || c->binding || c->timewarp) return TEMPO_ERR_STATE;
    if(strcmp(tempo_plan_policy(tempo_runtime_plan(c->runtime)),"time_warp")) return TEMPO_ERR_UNSUPPORTED;
    tempo_commit_protocol_t p={TEMPO_V2_INIT(tempo_commit_protocol_t),.context=c,.commit=distributed_commit};
    int rc=tempo_speculation_set_commit_protocol(c->runtime,&p);
    if(rc==TEMPO_OK) c->timewarp=true;
    return rc;
}
static int output_bound(void *self,tempo_bound_t *out)
{ remote *w=self; if(w->owner->failure) return w->owner->failure; *out=w->bound; return TEMPO_OK; }
static void destroy(void *self) { ((remote *)self)->bound_to_runtime=false; }
tempo_process_t *tempo_process_new(tempo_runtime_t *runtime,tempo_wire_peer_t *peer,const tempo_process_config_t *cfg)
{
    if(!runtime || !peer || !cfg || cfg->abi_version!=TEMPO_ABI_V2 || cfg->struct_size!=sizeof(*cfg) || !cfg->epoch ||
        !cfg->max_workers || cfg->max_workers>65536 || cfg->max_payload<128 || cfg->max_payload>TEMPO_WIRE_MAX_PAYLOAD ||
        !cfg->max_effects || cfg->max_effects>1048576 || !cfg->receive_window || cfg->receive_window>1048576 || !cfg->max_receipts || cfg->max_receipts>1048576 || !cfg->io_budget || !cfg->timeout_ms || cfg->max_receipt_bytes<64) return NULL;
    tempo_process_t *c=calloc(1,sizeof(*c)); if(!c) return NULL;
    c->workers=calloc(cfg->max_workers,sizeof(*c->workers)); if(!c->workers) { free(c); return NULL; }
    c->observation_capacity=tempo_runtime_configuration(runtime).diagnostic_capacity;
    if(c->observation_capacity) c->observations=calloc(c->observation_capacity,sizeof(*c->observations));
    if((c->observation_capacity && !c->observations) || tempo_runtime_set_epoch(runtime,cfg->epoch)<0) {
        free(c->observations); free(c->workers); free(c); return NULL;
    }
    c->runtime=runtime; c->peer=peer; c->cfg=*cfg; return c;
}
void tempo_process_free(tempo_process_t *c)
{
    if(!c) return;
    for(uint32_t i=0;i<c->count;i++) { tempo_request_ledger_free(c->workers[i].ledger); free(c->workers[i].values_seen); }
    tempo_wire_peer_free(c->peer); free(c->observations); free(c->workers); free(c);
}
int tempo_process_add_worker(tempo_process_t *c,uint32_t participant,uint32_t endpoint)
{
    if(!c || participant>=tempo_plan_n_participants(tempo_runtime_plan(c->runtime)) || endpoint==c->cfg.authority) return TEMPO_ERR_INVALID_ARG;
    if(c->failure) return c->failure;
    if(c->binding || c->count==c->cfg.max_workers) return TEMPO_ERR_STATE;
    for(uint32_t i=0;i<c->count;i++) if(c->workers[i].participant==participant || c->workers[i].endpoint==endpoint) return TEMPO_ERR_DUPLICATE;
    const tempo_plan_t *plan=tempo_runtime_plan(c->runtime);
    uint32_t outputs=tempo_plan_n_outputs(plan,participant); uint64_t snapshot=TEMPO_WIRE_EFFECT_BATCH_HEADER_SIZE;
    for(uint32_t i=0;i<outputs;i++) {
        tempo_port_desc_t port; tempo_plan_local_port(plan,participant,TEMPO_PORT_OUTPUT,i,&port);
        snapshot+=TEMPO_WIRE_EFFECT_HEADER_SIZE+(uint64_t)port.max_bytes;
    }
    if(outputs>c->cfg.max_effects || snapshot>c->cfg.max_payload) return fail(c,NULL,TEMPO_ERR_CONFIG,"participant candidate outputs exceed negotiated batch capacity");
    for(uint32_t i=0;i<tempo_plan_n_inputs(plan,participant);i++) {
        tempo_port_desc_t port; tempo_plan_local_port(plan,participant,TEMPO_PORT_INPUT,i,&port);
        if(port.max_bytes>c->cfg.max_payload-128) return fail(c,NULL,TEMPO_ERR_CONFIG,"participant input exceeds negotiated EVENT payload capacity");
    }
    tempo_request_ledger_config_t lc={TEMPO_V2_INIT(tempo_request_ledger_config_t),.worker=endpoint,.authority=c->cfg.authority,
        .epoch=c->cfg.epoch,.receive_window=c->cfg.receive_window,.max_records=c->cfg.max_receipts,.max_bytes=c->cfg.max_receipt_bytes};
    tempo_request_ledger_t *ledger=tempo_request_ledger_new(&lc); if(!ledger) return TEMPO_ERR_NO_MEMORY;
    uint32_t n=tempo_plan_n_outputs(tempo_runtime_plan(c->runtime),participant);
    bool *seen=n?calloc(n,sizeof(*seen)):NULL;
    if(n && !seen) { tempo_request_ledger_free(ledger); return TEMPO_ERR_NO_MEMORY; }
    c->workers[c->count++]=(remote){.owner=c,.participant=participant,.endpoint=endpoint,.ledger=ledger,.phase=REG,.values_seen=seen}; return TEMPO_OK;
}
static int compare(const void *a,const void *b)
{ uint32_t x=((const remote *)a)->endpoint,y=((const remote *)b)->endpoint; return (x>y)-(x<y); }
int tempo_process_bind(tempo_process_t *c)
{
    if(!c || !c->count || c->binding) return TEMPO_ERR_INVALID_ARG;
    if(c->failure) return c->failure;
    if(tempo_runtime_epoch(c->runtime)!=c->cfg.epoch) return fail(c,NULL,TEMPO_ERR_STATE,"runtime epoch changed after coordinator setup");
    if(c->timewarp && c->count!=tempo_plan_n_participants(tempo_runtime_plan(c->runtime)))
        return fail(c,NULL,TEMPO_ERR_UNSUPPORTED,"distributed Time Warp requires all LPs to use the quiescent worker profile");
    c->binding=true; qsort(c->workers,c->count,sizeof(*c->workers),compare);
    int rc=wait_for(c,NULL,0); if(rc<0) return rc;
    for(uint32_t i=0;i<c->count;i++) {
        remote *w=&c->workers[i];
        tempo_adapter_t a={TEMPO_V2_INIT(tempo_adapter_t),.name="native-process",.capabilities=w->caps,
            .initialize=initialize,.event=(w->caps.features&TEMPO_FEATURE_EVENT)?event:NULL,
            .advance=((w->caps.features&TEMPO_FEATURE_VARIABLE_STEP)||w->caps.fixed_step)?advance:NULL,
            .output_bound=(w->caps.features&TEMPO_FEATURE_OUTPUT_BOUND)?output_bound:NULL,.destroy=destroy};
        if(c->timewarp) { a.save_state=save_state; a.restore_state=restore_state; a.release_state=release_state; }
        rc=tempo_runtime_bind(c->runtime,w->participant,&a,w); if(rc<0) return fail(c,w,rc,"cannot bind worker to native runtime");
        w->bound_to_runtime=true;
    }
    return TEMPO_OK;
}
int tempo_process_close(tempo_process_t *c,const uint32_t *brokers,uint32_t count)
{
    if(!c || (count && !brokers)) return TEMPO_ERR_INVALID_ARG;
    if(c->failure) return c->failure;
    if(c->closed) return TEMPO_OK;
    if(c->active || tempo_runtime_completion(c->runtime)!=TEMPO_COMPLETE) return TEMPO_ERR_STATE;
    for(uint32_t i=0;i<c->count;i++) {
        remote *w=&c->workers[i]; int rc=wait_for(c,w,2); if(rc<0) return rc;
        begin(w,OP_CLOSE,1,CLOSING); rc=raw(c,w,w->endpoint,TEMPO_WIRE_SHUTDOWN,1,NULL,0);
        if(rc==TEMPO_OK) rc=wait_for(c,w,3);
        c->active=NULL; if(rc<0) return rc;
    }
    for(uint32_t i=0;i<count;i++) {
        int rc=raw(c,NULL,brokers[i],TEMPO_WIRE_SHUTDOWN,1,NULL,0); if(rc<0) return rc;
        uint64_t start=millis();
        while(tempo_wire_queued_bytes(c->peer)) {
            rc=tempo_wire_flush(c->peer,c->cfg.io_budget); if(rc<0) return fail(c,NULL,rc,tempo_wire_peer_error(c->peer));
            if(millis()-start>=c->cfg.timeout_ms) return fail(c,NULL,TEMPO_ERR_IO,"timeout sending broker shutdown");
            if(rc==TEMPO_WAITING) { struct timespec pause={.tv_nsec=100000}; nanosleep(&pause,NULL); }
        }
    }
    c->closed=true; return TEMPO_OK;
}
const char *tempo_process_error(const tempo_process_t *c) { return c?c->error:"invalid process coordinator"; }
const tempo_process_observation_t *tempo_process_observations(const tempo_process_t *c,size_t *count,uint64_t *dropped)
{
    if(count) *count=c?c->n_observations:0;
    if(dropped) *dropped=c?c->observations_dropped:0;
    return c?c->observations:NULL;
}
