#include "tempo/tempo.h"
#include "tempo_test.h"
#define OK(x) CHECK_I((x),TEMPO_OK)
static tempo_wire_message_t envelope(uint16_t type,uint64_t seq,uint64_t id)
{
    return (tempo_wire_message_t){TEMPO_V2_INIT(tempo_wire_message_t),.type=type,
        .epoch=17,.source=1,.destination=0,.origin=1,.sequence=seq,.request_id=id,.covered_sequence=seq-1};
}
static tempo_wire_frame_t *request(uint64_t seq,uint64_t id)
{
    tempo_wire_message_t m=envelope(TEMPO_WIRE_TIME_REQUEST,seq,id); tempo_wire_frame_t *f=NULL;
    tempo_time_request_t r={.request_id=id,.desired={10000000,0}};
    OK(tempo_wire_pack_request(&m,&r,4096,&f)); return f;
}
static tempo_wire_frame_t *reached(uint64_t seq,uint64_t id,uint64_t time)
{
    tempo_wire_message_t m=envelope(TEMPO_WIRE_REACHED,seq,id); tempo_wire_frame_t *f=NULL;
    tempo_step_result_t r={.request_id=id,.reached={time,0},.phase=TEMPO_PRE_EVENT,.reason=TEMPO_EVENT};
    OK(tempo_wire_pack_reached(&m,&r,4096,&f)); return f;
}
static tempo_wire_frame_t *effect(uint64_t seq,uint64_t time)
{
    tempo_wire_message_t m=envelope(TEMPO_WIRE_EVENT,seq,42); tempo_wire_frame_t *f=NULL;
    tempo_message_t e={.instance=seq,.epoch=17,.origin_sequence=seq,.source=10,.destination=11,
        .production={time,0},.receive={time,1},.order={.tag={time,1},.source=10,.destination=11,.emission=seq},
        .value={.type=TEMPO_TYPE_FLOAT64,.scalar.f64=1}};
    OK(tempo_wire_pack_event(&m,&e,4096,&f)); return f;
}
static tempo_request_ledger_t *ledger(uint32_t records)
{
    tempo_request_ledger_config_t cfg={TEMPO_V2_INIT(tempo_request_ledger_config_t),
        .worker=1,.authority=0,.epoch=17,.receive_window=32,.max_records=records,.max_bytes=4096};
    tempo_request_ledger_t *l=tempo_request_ledger_new(&cfg); CHECK(l); return l;
}
static void authorize(tempo_request_ledger_t *l)
{
    tempo_wire_frame_t *f=request(1,42); OK(tempo_request_ledger_request(l,f)); tempo_wire_frame_free(f);
    tempo_time_grant_t g={.request_id=42,.allowed={8000000,0},.phase=TEMPO_PRE_EVENT};
    OK(tempo_request_ledger_authorize(l,tempo_tag(0,0),&g));
    CHECK_I(tempo_request_ledger_authorize(l,tempo_tag(0,0),&g),TEMPO_COORD_DUPLICATE);
}
static void covered_completion(void)
{
    tempo_request_ledger_t *l=ledger(16); authorize(l);
    tempo_wire_frame_t *r=reached(4,42,7300000),*a=effect(2,7300000),*b=effect(3,7300000);
    tempo_step_result_t result; tempo_time_request_t pending; tempo_message_t e;
    OK(tempo_request_ledger_pending(l,&pending)); CHECK_U64(pending.desired.time,10000000);
    OK(tempo_request_ledger_reached(l,r)); CHECK_I(tempo_request_ledger_ready(l,&result),TEMPO_WAITING);
    OK(tempo_request_ledger_prepare_effect(l,b,&e)); CHECK_U64(e.instance,3); OK(tempo_request_ledger_registered(l,3));
    CHECK_U64(tempo_request_ledger_prefix(l),1);
    OK(tempo_request_ledger_prepare_effect(l,a,&e)); OK(tempo_request_ledger_prepare_effect(l,a,&e));
    CHECK_I(tempo_request_ledger_ready(l,&result),TEMPO_WAITING);
    CHECK_I(tempo_request_ledger_retire(l,2),TEMPO_ERR_INVALID_ARG);
    OK(tempo_request_ledger_registered(l,2)); CHECK_U64(tempo_request_ledger_prefix(l),4);
    OK(tempo_request_ledger_ready(l,&result)); CHECK_U64(result.reached.time,7300000); CHECK_U64(result.request_id,42);
    CHECK_I(tempo_request_ledger_prepare_effect(l,a,&e),TEMPO_COORD_DUPLICATE);
    OK(tempo_request_ledger_accept(l,42)); CHECK_I(tempo_request_ledger_accept(l,42),TEMPO_COORD_DUPLICATE);
    tempo_wire_frame_t *next=request(5,43),*old=reached(6,42,7300000);
    OK(tempo_request_ledger_request(l,next)); CHECK_I(tempo_request_ledger_reached(l,old),TEMPO_COORD_STALE);
    CHECK_I(tempo_request_ledger_ready(l,&result),TEMPO_WAITING);
    OK(tempo_request_ledger_retire(l,6)); CHECK_I(tempo_request_ledger_prepare_effect(l,a,&e),TEMPO_COORD_DUPLICATE);
    OK(tempo_request_ledger_reset(l,18)); CHECK_I(tempo_request_ledger_request(l,next),TEMPO_COORD_STALE);
    CHECK_U64(tempo_request_ledger_prefix(l),0);
    tempo_wire_frame_free(r); tempo_wire_frame_free(a); tempo_wire_frame_free(b); tempo_wire_frame_free(next); tempo_wire_frame_free(old);
    tempo_request_ledger_free(l);
}
static void invalid_results(void)
{
    for (unsigned mode=0;mode<5;mode++) {
        tempo_request_ledger_t *l=ledger(16); authorize(l); tempo_wire_frame_t *f=NULL,*e=NULL; tempo_message_t value;
        if (mode==0) f=reached(2,42,9000000); /* overshoot */
        if (mode==1) { e=effect(4,7000000); OK(tempo_request_ledger_prepare_effect(l,e,&value)); f=reached(3,42,7300000); }
        if (mode==2) { e=effect(2,7500000); OK(tempo_request_ledger_prepare_effect(l,e,&value)); f=reached(3,42,7300000); }
        if (mode==3) { e=reached(3,42,7300000); OK(tempo_request_ledger_reached(l,e)); f=reached(3,42,7400000); }
        if (mode==4) f=reached(1,42,7300000); /* completion preceding request */
        CHECK(tempo_request_ledger_reached(l,f)<0); CHECK(strstr(tempo_request_ledger_error(l),"worker 1 request 42"));
        tempo_step_result_t result; CHECK(tempo_request_ledger_ready(l,&result)<0);
        tempo_wire_frame_free(f); tempo_wire_frame_free(e); tempo_request_ledger_free(l);
    }
}
static void budgets_and_order(void)
{
    tempo_request_ledger_t *l=ledger(2); authorize(l); tempo_message_t e;
    tempo_wire_frame_t *a=effect(2,7300000),*r=reached(3,42,7300000);
    OK(tempo_request_ledger_prepare_effect(l,a,&e)); OK(tempo_request_ledger_registered(l,2));
    CHECK_I(tempo_request_ledger_reached(l,r),TEMPO_ERR_OVERFLOW); CHECK_U64(tempo_request_ledger_prefix(l),2);
    OK(tempo_request_ledger_reset(l,18)); tempo_request_ledger_free(l);
    l=ledger(2); authorize(l); OK(tempo_request_ledger_retire(l,1));
    OK(tempo_request_ledger_prepare_effect(l,a,&e)); OK(tempo_request_ledger_registered(l,2));
    OK(tempo_request_ledger_reached(l,r)); OK(tempo_request_ledger_accept(l,42)); tempo_request_ledger_free(l);
    tempo_wire_frame_free(a); tempo_wire_frame_free(r);
    l=ledger(4); r=request(2,42); OK(tempo_request_ledger_request(l,r));
    tempo_time_request_t pending; CHECK_I(tempo_request_ledger_pending(l,&pending),TEMPO_WAITING);
    tempo_time_grant_t g={.request_id=42,.allowed={8000000,0},.phase=TEMPO_PRE_EVENT};
    CHECK_I(tempo_request_ledger_authorize(l,tempo_tag(0,0),&g),TEMPO_WAITING);
    tempo_wire_frame_free(r); tempo_request_ledger_free(l);
}
int main(void) { RUN(covered_completion); RUN(invalid_results); RUN(budgets_and_order); return TEST_RESULT(); }
