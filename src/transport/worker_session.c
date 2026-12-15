#define _POSIX_C_SOURCE 200809L
#include "tempo/worker_session.h"
#include "tempo/wire_records.h"
#include "bytes.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "wait.h"
struct tempo_worker_session {
    tempo_worker_t *worker;
    tempo_wire_peer_t *peer;
    tempo_worker_session_config_t cfg;
    tempo_wire_frame_t **receipts,*responses[6];
    uint32_t count,n_responses,next_response;
    uint64_t receipt_bytes,last_sequence,retired,out_sequence,request_id,event_id,state_id;
    tempo_time_t end;
    bool initialized,outstanding,stopping;
    int failure,io_failure;
    char error[512];
};
static tempo_wire_message_t envelope(tempo_worker_session_t *s,tempo_wire_type_t type,uint64_t request)
{
    return (tempo_wire_message_t){TEMPO_V2_INIT(tempo_wire_message_t),.type=type,
        .source=s->cfg.worker,.origin=s->cfg.worker,.destination=s->cfg.authority,.epoch=s->cfg.epoch,
        .sequence=s->out_sequence+1,.covered_sequence=s->out_sequence,.request_id=request};
}
static int append(tempo_worker_session_t *s,tempo_wire_frame_t *f)
{
    if (s->n_responses==6 || s->out_sequence==UINT64_MAX) { tempo_wire_frame_free(f); return TEMPO_ERR_OVERFLOW; }
    s->responses[s->n_responses++]=f; s->out_sequence++; return TEMPO_OK;
}
static int raw(tempo_worker_session_t *s,tempo_wire_type_t type,uint64_t request,const uint8_t *bytes,uint32_t size)
{
    tempo_wire_message_t m=envelope(s,type,request); m.payload=bytes; m.payload_size=size;
    tempo_wire_frame_t *f=NULL; int rc=tempo_wire_encode(&m,s->cfg.max_payload,&f); return rc<0?rc:append(s,f);
}
static void clear_responses(tempo_worker_session_t *s)
{
    for (uint32_t i=s->next_response;i<s->n_responses;i++) tempo_wire_frame_free(s->responses[i]);
    s->n_responses=s->next_response=0;
}
static int fail(tempo_worker_session_t *s,int code,uint64_t request,const char *message,bool io)
{
    if (!s->failure) {
        s->failure=code<0?code:TEMPO_ERR_STATE;
        snprintf(s->error,sizeof(s->error),"worker endpoint %u operation %llu: %s",s->cfg.worker,(unsigned long long)request,message);
        clear_responses(s);
        if (!io) {
            uint8_t bytes[512]; uint32_t size=(uint32_t)strlen(s->error);
            if (size>sizeof(bytes)-4) size=sizeof(bytes)-4;
            if (size>s->cfg.max_payload-4) size=s->cfg.max_payload-4;
            put32(bytes,(uint32_t)(int32_t)s->failure); memcpy(bytes+4,s->error,size);
            if (size<strlen(s->error) && size>=3) memcpy(bytes+4+size-3,"...",3);
            if (raw(s,TEMPO_WIRE_FAILURE,request,bytes,size+4)<0) io=true;
        }
        s->io_failure=io;
    }
    return s->failure;
}
static int capabilities(tempo_worker_session_t *s,uint64_t request)
{
    tempo_capabilities_v2_t c; int rc=tempo_worker_capabilities(s->worker,&c); if (rc<0) return rc;
    c.features&=~TEMPO_FEATURE_KNOWN_ACTIVITY;
    tempo_wire_message_t m=envelope(s,TEMPO_WIRE_CAPABILITIES,request); tempo_wire_frame_t *f=NULL;
    rc=tempo_wire_pack_capabilities(&m,&c,s->cfg.max_payload,&f); return rc<0?rc:append(s,f);
}
static int outputs(tempo_worker_session_t *s,uint64_t request)
{
    size_t count=tempo_worker_effect_count(s->worker);
    tempo_worker_config_t cfg=tempo_worker_configuration(s->worker);
    uint32_t n_values=tempo_plan_n_outputs(tempo_worker_plan(s->worker),cfg.participant);
    if (count>UINT32_MAX-n_values) return TEMPO_ERR_OVERFLOW;
    size_t total=count+n_values;
    if (total>(s->cfg.max_payload-TEMPO_WIRE_EFFECT_BATCH_HEADER_SIZE)/TEMPO_WIRE_EFFECT_HEADER_SIZE) return TEMPO_ERR_OVERFLOW;
    const tempo_worker_effect_t **effects=total?malloc(total*sizeof(*effects)):NULL;
    tempo_worker_effect_t *values=n_values?calloc(n_values,sizeof(*values)):NULL;
    if ((total && !effects) || (n_values && !values)) { free(effects); free(values); return TEMPO_ERR_NO_MEMORY; }
    for (size_t i=0;i<count;i++) effects[i]=tempo_worker_effect(s->worker,i);
    int rc=TEMPO_OK;
    for (uint32_t i=0;i<n_values;i++) {
        values[i]=(tempo_worker_effect_t){.kind=TEMPO_WORKER_VALUE,.port=i,
            .production=tempo_worker_reached(s->worker),.receive=tempo_worker_reached(s->worker)};
        rc=tempo_worker_value(s->worker,i,&values[i].value); if (rc<0) break;
        effects[count+i]=&values[i];
    }
    tempo_wire_message_t m=envelope(s,TEMPO_WIRE_OUTPUT_BATCH,request); tempo_wire_frame_t *f=NULL;
    if (rc==TEMPO_OK) rc=tempo_wire_pack_effects(&m,effects,(uint32_t)total,s->cfg.max_payload,&f);
    free(effects); free(values);
    if (rc<0) return rc;
    if ((rc=append(s,f))<0) return rc;
    /* The owned immutable frame is now part of the ordered response queue. */
    return tempo_worker_acknowledge(s->worker);
}
static int bound(tempo_worker_session_t *s,uint64_t request)
{
    tempo_bound_t b; int rc=tempo_worker_output_bound(s->worker,&b); if (rc<0) return rc;
    if (!b.known) b=(tempo_bound_t){0};
    /* Infinity is not a legal receive tag. Both open/closed intrinsic infinity
     * promises exclude every possible event; canonical wire form is closed. */
    if (b.known && b.tag.time==TEMPO_TIME_NEVER) b.phase=TEMPO_CLOSED_BOUNDARY;
    tempo_wire_message_t m=envelope(s,TEMPO_WIRE_BOUND_UPDATE,request);
    b.epoch=m.epoch; b.covered_sequence=m.covered_sequence;
    tempo_wire_frame_t *f=NULL; rc=tempo_wire_pack_bound(&m,&b,s->cfg.max_payload,&f); return rc<0?rc:append(s,f);
}
static int request_time(tempo_worker_session_t *s)
{
    tempo_capabilities_v2_t c; int rc=tempo_worker_capabilities(s->worker,&c); if (rc<0) return rc;
    if (s->outstanding || (!(c.features&TEMPO_FEATURE_VARIABLE_STEP) && !c.fixed_step) || tempo_worker_reached(s->worker).time>=s->end) return TEMPO_OK;
    if (s->request_id==UINT64_MAX) return TEMPO_ERR_OVERFLOW;
    tempo_time_request_t req={.request_id=++s->request_id,.desired={s->end,0}};
    tempo_wire_message_t m=envelope(s,TEMPO_WIRE_TIME_REQUEST,req.request_id); tempo_wire_frame_t *f=NULL;
    rc=tempo_wire_pack_request(&m,&req,s->cfg.max_payload,&f); if (rc<0) return rc;
    rc=append(s,f); if (rc==TEMPO_OK) s->outstanding=true; return rc;
}
static int command(tempo_worker_session_t *s,const tempo_wire_frame_t *f)
{
    const tempo_wire_message_t *m=tempo_wire_message(f); uint64_t id=m->request_id; int rc=TEMPO_OK;
    if (!id) return fail(s,TEMPO_ERR_STATE,id,"command requires a nonzero request ID",false);
    if (m->type==TEMPO_WIRE_SHUTDOWN) {
        if (m->payload_size) return fail(s,TEMPO_ERR_IO,id,"SHUTDOWN payload must be empty",false);
        rc=raw(s,TEMPO_WIRE_SHUTDOWN,id,NULL,0); s->stopping=true;
    } else if (m->type==TEMPO_WIRE_INITIALIZE) {
        tempo_worker_config_t c=tempo_worker_configuration(s->worker);
        if (s->initialized || m->payload_size!=16 || get64(m->payload)!=c.start || get64(m->payload+8)!=s->end)
            return fail(s,TEMPO_ERR_STATE,id,"INITIALIZE does not match provisioned run or repeats initialization",false);
        rc=tempo_worker_start(s->worker);
        if (rc==TEMPO_OK) { s->initialized=true; rc=capabilities(s,id); }
        if (rc==TEMPO_OK) rc=outputs(s,id);
        if (rc==TEMPO_OK) rc=bound(s,id);
        if (rc==TEMPO_OK) rc=raw(s,TEMPO_WIRE_READY,id,NULL,0);
        if (rc==TEMPO_OK) rc=request_time(s);
    } else if (!s->initialized) return fail(s,TEMPO_ERR_STATE,id,"operation before INITIALIZE",false);
    else if (m->type>=TEMPO_WIRE_TW_SAVE && m->type<=TEMPO_WIRE_TW_COMMIT) {
        if(!tempo_worker_is_speculative(s->worker) || id<=s->state_id)
            return fail(s,TEMPO_ERR_STATE,id,"unsupported or stale speculative state operation",false);
        s->state_id=id;
        if(m->type==TEMPO_WIRE_TW_SAVE) {
            uint64_t token=0,bytes=0; uint8_t data[16];
            if(m->payload_size) rc=TEMPO_ERR_IO;
            else rc=tempo_worker_save(s->worker,&token,&bytes);
            put64(data,token); put64(data+8,bytes);
            if(rc==TEMPO_OK) rc=raw(s,TEMPO_WIRE_TW_STATE,id,data,sizeof(data));
        } else {
            if(m->type==TEMPO_WIRE_TW_RESTORE || m->type==TEMPO_WIRE_TW_RELEASE) {
                if(m->payload_size!=8) rc=TEMPO_ERR_IO;
                else rc=m->type==TEMPO_WIRE_TW_RESTORE?tempo_worker_restore(s->worker,get64(m->payload)):tempo_worker_release(s->worker,get64(m->payload));
            } else {
                if(m->payload_size!=12) rc=TEMPO_ERR_IO;
                else rc=tempo_worker_commit(s->worker,tempo_tag(get64(m->payload),get32(m->payload+8)),m->type==TEMPO_WIRE_TW_PREPARE);
            }
            if(rc==TEMPO_OK) rc=raw(s,TEMPO_WIRE_TW_ACK,id,m->payload,m->payload_size);
        }
    } else if (m->type==TEMPO_WIRE_EVENT || m->type==TEMPO_WIRE_TW_EVENT) {
        if((m->type==TEMPO_WIRE_TW_EVENT)!=tempo_worker_is_speculative(s->worker))
            return fail(s,TEMPO_ERR_UNSUPPORTED,id,"event category does not match negotiated execution profile",false);
        if (id<=s->event_id) return fail(s,TEMPO_ERR_STATE,id,"stale event operation ID",false);
        tempo_message_t e; rc=tempo_wire_unpack_event(f,&e);
        if (rc==TEMPO_OK) rc=tempo_worker_event(s->worker,&e);
        if (rc==TEMPO_OK) { s->event_id=id; rc=outputs(s,id); }
        if (rc==TEMPO_OK) rc=bound(s,id);
        if (rc==TEMPO_OK) rc=raw(s,TEMPO_WIRE_READY,id,NULL,0);
    } else if (m->type==TEMPO_WIRE_TIME_GRANT) {
        if (!s->outstanding || id!=s->request_id) return fail(s,TEMPO_ERR_STATE,id,"grant does not match outstanding worker request",false);
        tempo_time_grant_t g; tempo_step_result_t result;
        rc=tempo_wire_unpack_grant(f,&g);
        if (rc==TEMPO_OK && g.allowed.time>s->end) rc=TEMPO_ERR_PARTICIPANT;
        if (rc==TEMPO_OK) rc=tempo_worker_advance(s->worker,&g,&result);
        if (rc==TEMPO_OK) rc=outputs(s,id);
        bool finished=rc==TEMPO_OK && result.reason==TEMPO_FINISHED;
        if (rc==TEMPO_OK && !finished) rc=bound(s,id);
        if (rc==TEMPO_OK) {
            tempo_wire_message_t reply=envelope(s,TEMPO_WIRE_REACHED,id); tempo_wire_frame_t *frame=NULL;
            rc=tempo_wire_pack_reached(&reply,&result,s->cfg.max_payload,&frame);
            if (rc==TEMPO_OK) rc=append(s,frame);
        }
        if (rc==TEMPO_OK) { s->outstanding=false; rc=finished?raw(s,TEMPO_WIRE_FINISHED,id,NULL,0):request_time(s); }
    } else return fail(s,TEMPO_ERR_UNSUPPORTED,id,"unsupported worker command category",false);
    if (rc!=TEMPO_OK) {
        const char *error=tempo_worker_error(s->worker);
        return fail(s,rc,id,error[0]?error:"cannot encode/execute bounded operation response",false);
    }
    return TEMPO_OK;
}
static int receive(tempo_worker_session_t *s,tempo_wire_frame_t *f)
{
    const tempo_wire_message_t *m=tempo_wire_message(f); uint64_t id=m->request_id;
    if (m->epoch<s->cfg.epoch) { tempo_wire_frame_free(f); return TEMPO_OK; }
    if (m->epoch!=s->cfg.epoch || m->source!=s->cfg.authority || m->origin!=s->cfg.authority || m->destination!=s->cfg.worker) {
        tempo_wire_frame_free(f); return fail(s,TEMPO_ERR_STATE,id,"wrong epoch or authoritative command endpoint",false);
    }
    if (m->sequence<=s->retired) { tempo_wire_frame_free(f); return TEMPO_OK; }
    if (m->sequence<=s->last_sequence) {
        for (uint32_t i=0;i<s->count;i++) if (tempo_wire_message(s->receipts[i])->sequence==m->sequence) {
            size_t a,b; const uint8_t *x=tempo_wire_bytes(f,&a),*y=tempo_wire_bytes(s->receipts[i],&b);
            bool equal=a==b && !memcmp(x,y,a); tempo_wire_frame_free(f);
            return equal?TEMPO_OK:fail(s,TEMPO_ERR_STATE,id,"conflicting duplicate command",false);
        }
        tempo_wire_frame_free(f); return fail(s,TEMPO_ERR_STATE,id,"command stream order regressed",false);
    }
    size_t bytes; tempo_wire_bytes(f,&bytes);
    if (s->count==s->cfg.max_receipts || bytes>s->cfg.max_receipt_bytes-s->receipt_bytes) {
        tempo_wire_frame_free(f); return fail(s,TEMPO_ERR_OVERFLOW,id,"command receipt budget exhausted",false);
    }
    s->receipts[s->count++]=f; s->receipt_bytes+=bytes; s->last_sequence=m->sequence;
    return command(s,f);
}
tempo_worker_session_t *tempo_worker_session_new(tempo_worker_t *worker,tempo_wire_peer_t *peer,const tempo_worker_session_config_t *cfg)
{
    if (!worker || !peer || !cfg || cfg->abi_version!=TEMPO_ABI_V2 || cfg->struct_size!=sizeof(*cfg) ||
        !cfg->epoch || cfg->worker==cfg->authority || cfg->max_payload<40 || cfg->max_payload>TEMPO_WIRE_MAX_PAYLOAD ||
        !cfg->max_receipts || cfg->max_receipts>1048576 || cfg->max_receipt_bytes<TEMPO_WIRE_HEADER_SIZE) return NULL;
    tempo_worker_session_t *s=calloc(1,sizeof(*s)); if (!s) return NULL;
    s->receipts=calloc(cfg->max_receipts,sizeof(*s->receipts)); if (!s->receipts) { free(s); return NULL; }
    s->worker=worker; s->peer=peer; s->cfg=*cfg; s->end=tempo_plan_end_time(tempo_worker_plan(worker));
    tempo_worker_config_t c=tempo_worker_configuration(worker); uint8_t registration[8]; put32(registration,c.participant); put32(registration+4,tempo_worker_is_speculative(worker)?3:2);
    if (raw(s,TEMPO_WIRE_REGISTER,0,registration,sizeof(registration))<0 || capabilities(s,0)<0) {
        clear_responses(s); free(s->receipts); free(s); return NULL;
    }
    return s;
}
void tempo_worker_session_free(tempo_worker_session_t *s)
{
    if (!s) return;
    clear_responses(s); for (uint32_t i=0;i<s->count;i++) tempo_wire_frame_free(s->receipts[i]);
    free(s->receipts); tempo_wire_peer_free(s->peer); tempo_worker_free(s->worker); free(s);
}
int tempo_worker_session_progress(tempo_worker_session_t *s,uint32_t budget,size_t bytes)
{
    if (!s || !budget || !bytes) return TEMPO_ERR_INVALID_ARG;
    bool moved=false;
    for (uint32_t i=0;i<budget;i++) {
        if (s->io_failure) return s->failure;
        if (s->next_response<s->n_responses) {
            /* Queue only into an empty peer: configured limits can never leave
             * one permanently unsendable frame disguised as backpressure. */
            if (!tempo_wire_queued_bytes(s->peer)) {
                int rc=tempo_wire_send(s->peer,s->responses[s->next_response]);
                if (rc<0) return fail(s,rc,0,"response exceeds peer queue or peer failed",true);
                s->responses[s->next_response++]=NULL; moved=true;
                if (s->next_response==s->n_responses) s->next_response=s->n_responses=0;
            }
        }
        uint64_t before=tempo_wire_queued_bytes(s->peer); int rc=tempo_wire_flush(s->peer,bytes);
        if (rc<0) return fail(s,rc,0,tempo_wire_peer_error(s->peer),true);
        if (before && rc!=TEMPO_WAITING) moved=true;
        if (s->n_responses || tempo_wire_queued_bytes(s->peer)) continue;
        if (s->failure) return s->failure;
        if (s->stopping) return TEMPO_COMPLETE;
        tempo_wire_frame_t *f=NULL; rc=tempo_wire_receive(s->peer,bytes,&f);
        if (rc<0 || rc==TEMPO_COMPLETE) return fail(s,rc<0?rc:TEMPO_ERR_IO,0,rc<0?tempo_wire_peer_error(s->peer):"authority EOF before SHUTDOWN",true);
        if (rc==TEMPO_PROGRESSED) { receive(s,f); moved=true; }
    }
    return moved?TEMPO_PROGRESSED:TEMPO_WAITING;
}
int tempo_worker_session_retire(tempo_worker_session_t *s,uint64_t sequence)
{
    if (!s || sequence<s->retired || sequence>s->last_sequence) return TEMPO_ERR_INVALID_ARG;
    if (s->failure) return s->failure;
    uint32_t n=0;
    while (n<s->count && tempo_wire_message(s->receipts[n])->sequence<=sequence) {
        size_t size; tempo_wire_bytes(s->receipts[n],&size); s->receipt_bytes-=size; tempo_wire_frame_free(s->receipts[n++]);
    }
    memmove(s->receipts,s->receipts+n,(s->count-n)*sizeof(*s->receipts)); s->count-=n; s->retired=sequence; return TEMPO_OK;
}
const char *tempo_worker_session_error(const tempo_worker_session_t *s) { return s?s->error:"invalid worker session"; }

int tempo_worker_session_run(tempo_worker_session_t *endpoint,uint32_t work_budget,size_t byte_budget,uint32_t idle_timeout_ms)
{
    if (!endpoint || !work_budget || !byte_budget || !idle_timeout_ms || idle_timeout_ms>3600000)
        return TEMPO_ERR_INVALID_ARG;
    uint64_t last=transport_wall_ms();
    for (;;) {
        int rc=tempo_worker_session_progress(endpoint,work_budget,byte_budget);
        if (rc<0 || rc==TEMPO_COMPLETE) return rc;
        uint64_t now=transport_wall_ms();
        if (now==UINT64_MAX || last==UINT64_MAX || now<last)
            return fail(endpoint,TEMPO_ERR_IO,endpoint->request_id,"native loop idle timeout/host clock failure",true);
        if (rc==TEMPO_PROGRESSED) last=now;
        else {
            if (now-last>=idle_timeout_ms) return fail(endpoint,TEMPO_ERR_IO,endpoint->request_id,"native loop idle timeout/host clock failure",true);
            transport_pause();
        }
    }
}
