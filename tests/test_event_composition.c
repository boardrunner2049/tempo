#include "tempo/tempo.h"
#include "tempo_test.h"
#define OK(call) CHECK_I((call),TEMPO_OK)
typedef struct { const tempo_adapter_context_t *ctx; tempo_time_t timer; unsigned count,destroyed,saves,releases; tempo_tag_t seen[8]; int64_t values[8]; bool echo,transmit,cycle,fail_save; } model;
static int init(void *self,const tempo_adapter_context_t *ctx,tempo_capabilities_v2_t *actual)
{
    model *m=self; m->ctx=ctx;
    if (m->timer==TEMPO_TIME_NEVER) return TEMPO_OK;
    tempo_payload_t one={.type=TEMPO_TYPE_INT64,.scalar.i64=1}; return tempo_schedule(ctx,0,tempo_tag(m->timer,0),&one);
}
static int event(void *self,const tempo_message_t *message)
{
    model *m=self; if (m->count==8) return TEMPO_ERR_OVERFLOW;
    m->seen[m->count]=message->receive; m->values[m->count++]=message->value.scalar.i64;
    if (m->transmit) return tempo_emit(m->ctx,0,message->receive,&message->value);
    if ((m->echo || m->cycle) && message->value.scalar.i64==1) {
        tempo_tag_t next; int rc=tempo_tag_after(message->receive,0,&next); if (rc<0) return rc;
        tempo_payload_t two={.type=TEMPO_TYPE_INT64,.scalar.i64=m->cycle?1:2}; return tempo_schedule(m->ctx,0,next,&two);
    }
    return TEMPO_OK;
}
static int reset(void *self) { model *m=self; m->count=0; return init(m,m->ctx,NULL); }
static void destroy(void *self) { ((model *)self)->destroyed++; }
static const tempo_adapter_t adapter={TEMPO_V2_INIT(tempo_adapter_t),.name="event-leaf",
    .capabilities={TEMPO_V2_INIT(tempo_capabilities_v2_t),.resolution=1,
        .features=TEMPO_FEATURE_EVENT|TEMPO_FEATURE_REGISTERED_WORK|TEMPO_FEATURE_RESET},
    .initialize=init,.event=event,.reset=reset,.destroy=destroy};
static int save_model(void *self,void **token,size_t *bytes)
{
    model *m=self,*copy=malloc(sizeof(*copy)); if (!copy) return TEMPO_ERR_NO_MEMORY;
    *copy=*m; *token=copy; *bytes=sizeof(*copy); m->saves++; return m->fail_save?TEMPO_ERR_STATE:TEMPO_OK;
}
static int restore_model(void *self,const void *token)
{
    model *m=self; unsigned saves=m->saves,releases=m->releases,destroyed=m->destroyed;
    *m=*(const model *)token; m->saves=saves; m->releases=releases; m->destroyed=destroyed; return TEMPO_OK;
}
static void release_model(void *self,void *token) { ((model *)self)->releases++; free(token); }
static tempo_adapter_t restorable_adapter(void)
{
    tempo_adapter_t a=adapter; a.capabilities.features|=TEMPO_FEATURE_RESTORE_COMPLETE|TEMPO_FEATURE_STAGED_EFFECTS;
    a.save_state=save_model; a.restore_state=restore_model; a.release_state=release_model; return a;
}
static tempo_plan_t *plans[2048]; static unsigned nplans;
static uint32_t microstep_limit=100;
static bool conservative_root;
static int registered_bound(void *context,tempo_runtime_t *r,uint32_t id,tempo_bound_t *out)
{
    /* Autonomous work is fully queued. The coordinator must still account for
     * local AND descendant queues independently of this provider. */
    *out=(tempo_bound_t){.known=1,.tag={TEMPO_TIME_NEVER,0},.phase=TEMPO_CLOSED_BOUNDARY};
    return TEMPO_OK;
}
static const tempo_bound_provider_t registry_provider={TEMPO_V2_INIT(tempo_bound_provider_t),
    .name="complete_registered_work",.production=registered_bound};
static int start_root(tempo_runtime_t *root)
{
    tempo_conservative_config_t cfg={TEMPO_V2_INIT(tempo_conservative_config_t),.window=10,.stall_limit=32,.provider=&registry_provider};
    return tempo_runtime_start(root,conservative_root?tempo_conservative_policy():tempo_event_policy(),conservative_root?&cfg:NULL);
}
static tempo_runtime_t *runtime(const char **names,uint32_t n)
{
    tempo_federation_spec_t *spec=tempo_spec_new(); OK(tempo_spec_set_policy(spec,"external")); OK(tempo_spec_set_end_time(spec,10));
    for (uint32_t i=0;i<n;i++) {
        uint32_t id; OK(tempo_spec_add_participant(spec,names[i],"event",&id));
        OK(tempo_spec_add_port(spec,id,"in",TEMPO_PORT_INPUT,TEMPO_TYPE_INT64,0,NULL));
    }
    tempo_diagnostics_t diagnostic; tempo_plan_t *plan=tempo_compile(spec,&diagnostic); CHECK(plan); plans[nplans++]=plan; tempo_spec_free(spec);
    tempo_runtime_config_t cfg={TEMPO_V2_INIT(tempo_runtime_config_t),.end=10,.work_budget=8,
        .max_microsteps=microstep_limit,.max_payload=64,.max_pending=64};
    tempo_runtime_t *r=tempo_runtime_new(plan,&cfg); CHECK(r); return r;
}
static void attach(tempo_runtime_t *parent,uint32_t id,tempo_runtime_t *child,uint32_t child_id)
{
    tempo_boundary_map_t input={0,child_id,0};
    tempo_composite_config_t cfg={TEMPO_V2_INIT(tempo_composite_config_t),.inputs=&input,.n_inputs=1,.max_progress_calls=100};
    OK(tempo_event_composite_bind(parent,id,child,&cfg));
}
static tempo_runtime_t *wrap(tempo_runtime_t *child,unsigned depth)
{
    for (unsigned i=0;i<depth;i++) {
        const char *names[]={"wrapper"}; tempo_runtime_t *parent=runtime(names,1); attach(parent,0,child,0);
        OK(tempo_runtime_start(parent,tempo_event_policy(),NULL)); child=parent;
    }
    return child;
}
typedef struct { tempo_semantic_key_t key; tempo_tag_t production; int64_t value; uint32_t cause; } normalized;
static unsigned run(bool nested,unsigned depth,normalized *records)
{
    model a={.timer=3,.echo=true},b={.timer=3},other={.timer=7}; tempo_runtime_t *root;
    if (nested) {
        const char *a_names[]={"A"},*b_names[]={"B"},*root_names[]={"outside","groupA","groupB"};
        tempo_runtime_t *ar=runtime(a_names,1),*br=runtime(b_names,1);
        OK(tempo_runtime_bind(ar,0,&adapter,&a)); OK(tempo_runtime_bind(br,0,&adapter,&b));
        OK(tempo_runtime_start(ar,tempo_event_policy(),NULL)); OK(tempo_runtime_start(br,tempo_event_policy(),NULL));
        ar=wrap(ar,depth); br=wrap(br,depth); root=runtime(root_names,3);
        OK(tempo_runtime_bind(root,0,&adapter,&other)); attach(root,1,ar,0); attach(root,2,br,0);
        tempo_payload_t external={.type=TEMPO_TYPE_INT64,.scalar.i64=9};
        OK(tempo_runtime_inject(root,1,0,tempo_tag(6,0),&external));
    } else {
        const char *names[]={"outside","B","A"}; root=runtime(names,3);
        OK(tempo_runtime_bind(root,0,&adapter,&other)); OK(tempo_runtime_bind(root,1,&adapter,&b)); OK(tempo_runtime_bind(root,2,&adapter,&a));
        tempo_payload_t external={.type=TEMPO_TYPE_INT64,.scalar.i64=9};
        OK(tempo_runtime_inject(root,2,0,tempo_tag(6,0),&external));
    }
    OK(start_root(root)); unsigned count=0;
    for (unsigned repeat=0;repeat<2;repeat++) {
        /* Even with child budget 8, one parent unit executes one leaf reaction. */
        const tempo_message_t *first=tempo_runtime_peek(root); CHECK(first); CHECK_U64(first->receive.time,3);
        uint64_t identity=first->instance;
        CHECK(tempo_runtime_progress_budget(root,1)==TEMPO_PROGRESSED); CHECK_U64(a.count,1); CHECK_U64(b.count,0);
        CHECK_U64(tempo_runtime_committed_count(root),1); CHECK_U64(tempo_runtime_committed_event(root,0)->instance,identity);
        CHECK(tempo_runtime_run(root)==TEMPO_COMPLETE); CHECK_U64(a.count,3); CHECK_U64(b.count,1); CHECK_U64(other.count,1);
        CHECK_U64(a.seen[0].time,3); CHECK_U64(a.seen[1].time,3); CHECK_U64(a.seen[1].microstep,1); CHECK_U64(a.seen[2].time,6);
        count=(unsigned)tempo_runtime_committed_count(root); CHECK_U64(count,5);
        for (unsigned i=0;i<count;i++) {
            const tempo_message_t *m=tempo_runtime_committed_event(root,i);
            uint32_t cause=0;
            for (unsigned j=0;j<i;j++) if (tempo_runtime_committed_event(root,j)->instance==m->cause) cause=j+1;
            if (m->cause) CHECK(cause);
            if (!repeat) records[i]=(normalized){m->order,m->production,m->value.scalar.i64,cause};
            else { CHECK_I(tempo_semantic_key_compare(&records[i].key,&m->order),0); CHECK_I(records[i].value,m->value.scalar.i64); }
        }
        if (!repeat) OK(tempo_runtime_reset(root));
    }
    tempo_runtime_free(root); CHECK_U64(a.destroyed,1); CHECK_U64(b.destroyed,1); CHECK_U64(other.destroyed,1);
    return count;
}
static void modeled_input(tempo_time_t delay)
{
    model source={.timer=3,.transmit=true},sink={.timer=TEMPO_TIME_NEVER};
    const char *names[]={"sink"}; tempo_runtime_t *child=runtime(names,1);
    OK(tempo_runtime_bind(child,0,&adapter,&sink)); OK(tempo_runtime_start(child,tempo_event_policy(),NULL)); child=wrap(child,3);
    tempo_federation_spec_t *spec=tempo_spec_new(); uint32_t id;
    OK(tempo_spec_set_policy(spec,"external")); OK(tempo_spec_set_end_time(spec,10));
    OK(tempo_spec_add_participant(spec,"source","event",&id));
    OK(tempo_spec_add_port(spec,0,"in",TEMPO_PORT_INPUT,TEMPO_TYPE_INT64,0,NULL));
    OK(tempo_spec_add_port(spec,0,"out",TEMPO_PORT_OUTPUT,TEMPO_TYPE_INT64,0,NULL));
    OK(tempo_spec_add_participant(spec,"box","event",&id));
    OK(tempo_spec_add_port(spec,1,"in",TEMPO_PORT_INPUT,TEMPO_TYPE_INT64,0,NULL));
    tempo_connection_config_t connection={TEMPO_V2_INIT(tempo_connection_config_t),.kind=TEMPO_COMM_EVENT,.delay=delay};
    OK(tempo_spec_connect(spec,"source.out","box.in",&connection,NULL));
    tempo_diagnostics_t diagnostic; tempo_plan_t *plan=tempo_compile(spec,&diagnostic); CHECK(plan); plans[nplans++]=plan; tempo_spec_free(spec);
    tempo_runtime_config_t cfg={TEMPO_V2_INIT(tempo_runtime_config_t),.end=10,.work_budget=8,.max_microsteps=100,.max_payload=64,.max_pending=64};
    tempo_runtime_t *root=tempo_runtime_new(plan,&cfg); CHECK(root); OK(tempo_runtime_bind(root,0,&adapter,&source)); attach(root,1,child,0);
    OK(start_root(root));
    for (unsigned repeat=0;repeat<2;repeat++) {
        CHECK(tempo_runtime_progress_budget(root,1)==TEMPO_PROGRESSED);
        const tempo_message_t *pending=tempo_runtime_peek(root); CHECK(pending); uint64_t identity=pending->instance;
        CHECK_U64(pending->production.time,3); CHECK_U64(pending->receive.time,3+delay);
        CHECK_U64(pending->receive.microstep,delay?0:1);
        CHECK(tempo_runtime_run(root)==TEMPO_COMPLETE); CHECK_U64(sink.count,1); CHECK_U64(tempo_runtime_committed_count(root),2);
        CHECK_U64(tempo_runtime_committed_event(root,1)->instance,identity); CHECK_U64(sink.seen[0].time,3+delay);
        CHECK_U64(sink.seen[0].microstep,delay?0:1);
        if (!repeat) OK(tempo_runtime_reset(root));
    }
    tempo_runtime_free(root); CHECK_U64(source.destroyed,1); CHECK_U64(sink.destroyed,1);
}
/* Export a source through several wrappers while retaining its local fanout.
 * Cross-sibling routing traverses both output and input boundary aliases. */
static tempo_runtime_t *graph(const char **names,uint32_t n,const char **from,const char **to,uint32_t edges,tempo_time_t delay)
{
    tempo_federation_spec_t *spec=tempo_spec_new(); uint32_t id;
    OK(tempo_spec_set_policy(spec,"external")); OK(tempo_spec_set_end_time(spec,10));
    for (uint32_t i=0;i<n;i++) {
        OK(tempo_spec_add_participant(spec,names[i],"event",&id));
        OK(tempo_spec_add_port(spec,id,"in",TEMPO_PORT_INPUT,TEMPO_TYPE_INT64,0,NULL));
        OK(tempo_spec_add_port(spec,id,"out",TEMPO_PORT_OUTPUT,TEMPO_TYPE_INT64,0,NULL));
    }
    tempo_connection_config_t connection={TEMPO_V2_INIT(tempo_connection_config_t),.kind=TEMPO_COMM_EVENT,.delay=delay};
    for (uint32_t i=0;i<edges;i++) OK(tempo_spec_connect(spec,from[i],to[i],&connection,NULL));
    tempo_diagnostics_t diagnostic; tempo_plan_t *plan=tempo_compile(spec,&diagnostic); CHECK(plan); plans[nplans++]=plan; tempo_spec_free(spec);
    tempo_runtime_config_t cfg={TEMPO_V2_INIT(tempo_runtime_config_t),.end=10,.work_budget=8,.max_microsteps=100,.max_payload=64,.max_pending=64};
    tempo_runtime_t *r=tempo_runtime_new(plan,&cfg); CHECK(r); return r;
}
static void attach_export(tempo_runtime_t *parent,uint32_t id,tempo_runtime_t *child)
{
    tempo_boundary_map_t input={0,0,0},output={0,0,0};
    tempo_composite_config_t cfg={TEMPO_V2_INIT(tempo_composite_config_t),.inputs=&input,.n_inputs=1,
        .outputs=&output,.n_outputs=1,.max_progress_calls=100};
    OK(tempo_event_composite_bind(parent,id,child,&cfg));
}
static void exported_output(bool nested,tempo_time_t delay,normalized *records)
{
    model source={.timer=3,.transmit=true},local={.timer=TEMPO_TIME_NEVER},sink={.timer=TEMPO_TIME_NEVER};
    tempo_runtime_t *root;
    if (nested) {
        const char *names[]={"source","local"},*from[]={"source.out"},*to[]={"local.in"};
        tempo_runtime_t *child=graph(names,2,from,to,1,delay);
        OK(tempo_runtime_bind(child,0,&adapter,&source)); OK(tempo_runtime_bind(child,1,&adapter,&local));
        /* Two identical source inputs must produce two occurrences on both routes. */
        tempo_payload_t value={.type=TEMPO_TYPE_INT64,.scalar.i64=1};
        OK(tempo_runtime_inject(child,0,0,tempo_tag(3,0),&value));
        OK(tempo_runtime_start(child,tempo_event_policy(),NULL));
        for (unsigned i=0;i<5;i++) {
            const char *wrapper[]={"wrapper"}; tempo_runtime_t *parent=graph(wrapper,1,NULL,NULL,0,0);
            attach_export(parent,0,child); OK(tempo_runtime_start(parent,tempo_event_policy(),NULL)); child=parent;
        }
        const char *sink_names[]={"sink"}; tempo_runtime_t *destination=graph(sink_names,1,NULL,NULL,0,0);
        OK(tempo_runtime_bind(destination,0,&adapter,&sink)); OK(tempo_runtime_start(destination,tempo_event_policy(),NULL));
        for (unsigned i=0;i<3;i++) {
            const char *wrapper[]={"wrapper"}; tempo_runtime_t *parent=graph(wrapper,1,NULL,NULL,0,0);
            attach_export(parent,0,destination); OK(tempo_runtime_start(parent,tempo_event_policy(),NULL)); destination=parent;
        }
        const char *root_names[]={"export","import"},*root_from[]={"export.out"},*root_to[]={"import.in"};
        root=graph(root_names,2,root_from,root_to,1,delay);
        attach_export(root,0,child); attach_export(root,1,destination);
    } else {
        const char *names[]={"source","local","sink"},*from[]={"source.out","source.out"},*to[]={"local.in","sink.in"};
        root=graph(names,3,from,to,2,delay);
        OK(tempo_runtime_bind(root,0,&adapter,&source)); OK(tempo_runtime_bind(root,1,&adapter,&local)); OK(tempo_runtime_bind(root,2,&adapter,&sink));
        tempo_payload_t value={.type=TEMPO_TYPE_INT64,.scalar.i64=1}; OK(tempo_runtime_inject(root,0,0,tempo_tag(3,0),&value));
    }
    OK(start_root(root));
    for (unsigned repeat=0;repeat<2;repeat++) {
        if (conservative_root && nested) {
            tempo_bound_t activity,bound;
            OK(tempo_runtime_activity_bound(root,0,&activity)); CHECK(activity.known);
            CHECK_U64(activity.tag.time,3); CHECK_I(activity.phase,TEMPO_PRE_EVENT);
            OK(tempo_runtime_connection_bound(root,0,&bound)); CHECK(bound.known);
            CHECK_U64(bound.tag.time,3+delay); CHECK_U64(bound.tag.microstep,delay?0:1);
        }
        CHECK(tempo_runtime_run(root)==TEMPO_COMPLETE); CHECK_U64(source.count,2); CHECK_U64(local.count,2); CHECK_U64(sink.count,2);
        CHECK_U64(tempo_runtime_committed_count(root),6);
        for (unsigned i=0;i<6;i++) {
            const tempo_message_t *m=tempo_runtime_committed_event(root,i); uint32_t cause=0;
            for (unsigned j=0;j<i;j++) if (tempo_runtime_committed_event(root,j)->instance==m->cause) cause=j+1;
            if (m->cause) CHECK(cause);
            if (!repeat) records[i]=(normalized){m->order,m->production,m->value.scalar.i64,cause};
            else { CHECK_I(tempo_semantic_key_compare(&records[i].key,&m->order),0); CHECK_U64(records[i].cause,cause); }
        }
        if (conservative_root && nested) {
            tempo_bound_t bound; OK(tempo_runtime_refresh_bounds(root));
            OK(tempo_runtime_connection_bound(root,0,&bound));
            CHECK_U64(bound.covered_sequence,2); CHECK_U64(bound.tag.time,TEMPO_TIME_NEVER);
        }
        CHECK_U64(sink.seen[0].time,3+delay); CHECK_U64(sink.seen[0].microstep,delay?0:1);
        if (!repeat) OK(tempo_runtime_reset(root));
    }
    tempo_runtime_free(root); CHECK_U64(source.destroyed,1); CHECK_U64(local.destroyed,1); CHECK_U64(sink.destroyed,1);
}
static tempo_runtime_t *restorable_child(const char *name,model *m,unsigned depth)
{
    const char *names[]={name}; tempo_runtime_t *child=graph(names,1,NULL,NULL,0,0);
    tempo_adapter_t a=restorable_adapter(); OK(tempo_runtime_bind(child,0,&a,m)); OK(tempo_runtime_start(child,tempo_event_policy(),NULL));
    for (unsigned i=0;i<depth;i++) {
        const char *wrapper[]={"wrapper"}; tempo_runtime_t *parent=graph(wrapper,1,NULL,NULL,0,0);
        attach_export(parent,0,child); OK(tempo_runtime_start(parent,tempo_event_policy(),NULL)); child=parent;
    }
    return child;
}
static void tree_restoration(void)
{
    model source={.timer=3,.transmit=true},sink={.timer=TEMPO_TIME_NEVER};
    tempo_runtime_t *a=restorable_child("source",&source,3),*b=restorable_child("sink",&sink,2);
    const char *names[]={"A","B"},*from[]={"A.out"},*to[]={"B.in"};
    tempo_runtime_t *root=graph(names,2,from,to,1,2); attach_export(root,0,a); attach_export(root,1,b);
    OK(start_root(root));
    tempo_capabilities_v2_t caps; OK(tempo_runtime_capabilities(root,0,&caps)); CHECK(caps.features&TEMPO_FEATURE_RESTORE_COMPLETE);
    tempo_scope_t *outer,*inner; OK(tempo_scope_begin(root,&outer));
    CHECK(tempo_runtime_progress_budget(root,1)==TEMPO_PROGRESSED); CHECK_U64(source.count,1); CHECK_U64(sink.count,0);
    uint64_t pending=tempo_runtime_peek(root)->instance; CHECK_U64(tempo_runtime_peek(root)->receive.time,5);
    CHECK_U64(tempo_runtime_committed_count(root),0); CHECK_U64(tempo_runtime_committed_count(a),0);
    const tempo_message_t *attempt=tempo_runtime_last_execution_event(root); CHECK(attempt); CHECK(attempt->flags&TEMPO_MESSAGE_PROVISIONAL);
    OK(tempo_scope_begin(root,&inner)); CHECK(tempo_runtime_run(root)==TEMPO_COMPLETE); CHECK_U64(sink.count,1);
    OK(tempo_scope_rewind(inner)); CHECK_U64(source.count,1); CHECK_U64(sink.count,0);
    CHECK_U64(tempo_runtime_peek(root)->instance,pending); CHECK(tempo_runtime_run(root)==TEMPO_COMPLETE);
    CHECK_U64(tempo_runtime_committed_count(root),0); OK(tempo_scope_accept(inner)); CHECK_U64(tempo_runtime_committed_count(root),0);
    /* Receive a late external occurrence through the root boundary. It must
     * survive every descendant rewind, and block acceptance/forward dispatch. */
    const char *external_name[]={"external"}; tempo_runtime_t *external=graph(external_name,1,NULL,NULL,0,0);
    tempo_payload_t value={.type=TEMPO_TYPE_INT64,.scalar.i64=9}; OK(tempo_runtime_inject(external,0,0,tempo_tag(2,0),&value));
    tempo_message_t input=*tempo_runtime_peek(external); input.order.destination=1;
    OK(tempo_scope_begin(root,&inner));
    /* Source stopped at 3, sibling at 5: a new event at 4 cannot rewind to
     * this parent's prefix even though the source's own checkpoint permits it. */
    const char *second_name[]={"second"}; tempo_runtime_t *second=graph(second_name,1,NULL,NULL,0,0);
    OK(tempo_runtime_inject(second,0,0,tempo_tag(4,0),&value)); tempo_message_t later=*tempo_runtime_peek(second);
    later.order.destination=1; OK(tempo_runtime_receive(root,tempo_runtime_epoch(root),0,0,&later));
    CHECK(tempo_scope_rewind(inner)==TEMPO_ERR_TIME_REGRESSION); CHECK_U64(source.count,1); CHECK_U64(sink.count,1);
    OK(tempo_runtime_receive(root,tempo_runtime_epoch(root),0,0,&input));
    CHECK(tempo_runtime_receive(root,tempo_runtime_epoch(root),0,0,&input)==TEMPO_COORD_DUPLICATE);
    CHECK(tempo_runtime_progress(root)==TEMPO_WAITING); CHECK(tempo_scope_accept(outer)==TEMPO_ERR_STATE);
    CHECK(tempo_scope_rewind(inner)==TEMPO_ERR_TIME_REGRESSION); CHECK_U64(source.count,1); CHECK_U64(sink.count,1);
    OK(tempo_scope_rewind(outer)); CHECK_U64(source.count,0); CHECK_U64(sink.count,0);
    CHECK_U64(tempo_runtime_peek(root)->instance,input.instance);
    CHECK(tempo_runtime_run(root)==TEMPO_COMPLETE); CHECK_U64(source.count,3); CHECK_U64(sink.count,3);
    CHECK_I(source.values[0],9); CHECK_I(sink.values[0],9); CHECK_U64(sink.seen[0].time,4); CHECK_U64(sink.seen[1].time,5); CHECK_U64(sink.seen[2].time,6);
    CHECK_U64(tempo_runtime_committed_count(root),0); OK(tempo_scope_accept(outer)); CHECK_U64(tempo_runtime_committed_count(root),6);
    CHECK_U64(tempo_runtime_committed_count(a),3); CHECK_U64(tempo_runtime_committed_count(b),3);
    for (unsigned i=0;i<6;i++) CHECK(!(tempo_runtime_committed_event(root,i)->flags&TEMPO_MESSAGE_PROVISIONAL));
    CHECK_U64(source.saves,source.releases); CHECK_U64(sink.saves,sink.releases);
    CHECK_U64(tempo_runtime_statistics(root).state_bytes,0);
    uint64_t epoch=tempo_runtime_epoch(root);
    OK(tempo_runtime_reset(root)); CHECK(tempo_runtime_receive(root,epoch,0,0,&input)==TEMPO_COORD_STALE);
    CHECK(tempo_runtime_run(root)==TEMPO_COMPLETE); CHECK_U64(source.count,1); CHECK_U64(sink.count,1);
    tempo_runtime_free(second); tempo_runtime_free(external); tempo_runtime_free(root); CHECK_U64(source.destroyed,1); CHECK_U64(sink.destroyed,1);
}
static void tree_state_cleanup(bool fail)
{
    model first={.timer=3,.transmit=true},second={.timer=TEMPO_TIME_NEVER,.fail_save=fail};
    tempo_runtime_t *a=restorable_child("first",&first,2),*b=restorable_child("second",&second,1);
    const char *names[]={"A","B"},*from[]={"A.out"},*to[]={"B.in"};
    tempo_runtime_t *root=graph(names,2,from,to,1,2); attach_export(root,0,a); attach_export(root,1,b);
    OK(start_root(root)); tempo_scope_t *scope=NULL;
    int rc=tempo_scope_begin(root,&scope);
    if (fail) { CHECK(rc<0); CHECK(!scope); CHECK_U64(first.saves,first.releases); }
    else {
        OK(rc); CHECK(tempo_runtime_progress_budget(root,1)==TEMPO_PROGRESSED);
        CHECK_U64(first.count,1); CHECK_U64(second.count,0);
        const char *external_names[]={"external"}; tempo_runtime_t *external=graph(external_names,1,NULL,NULL,0,0);
        tempo_payload_t value={.type=TEMPO_TYPE_INT64,.scalar.i64=9}; OK(tempo_runtime_inject(external,0,0,tempo_tag(2,0),&value));
        tempo_message_t message=*tempo_runtime_peek(external);
        OK(tempo_runtime_receive(root,tempo_runtime_epoch(root),0,0,&message)); tempo_runtime_free(external);
    }
    tempo_runtime_free(root);
    CHECK_U64(first.saves,first.releases); CHECK_U64(second.saves,second.releases);
    CHECK_U64(first.destroyed,1); CHECK_U64(second.destroyed,1);
}
static void partial_tree_scope(void)
{
    model source={.timer=3,.transmit=true},sink={.timer=TEMPO_TIME_NEVER};
    tempo_runtime_t *child=restorable_child("source",&source,1);
    const char *names[]={"box","sink"},*from[]={"box.out"},*to[]={"sink.in"};
    tempo_runtime_t *root=graph(names,2,from,to,1,0); attach_export(root,0,child);
    OK(tempo_runtime_bind(root,1,&adapter,&sink)); OK(start_root(root));
    tempo_checkpoint_t *checkpoint; OK(tempo_participant_save(root,0,&checkpoint));
    CHECK(tempo_runtime_run(root)==TEMPO_ERR_STATE); CHECK(strstr(tempo_runtime_error(root),"common enclosing scope"));
    CHECK_U64(source.count,0); CHECK_U64(sink.count,0);
    tempo_checkpoint_release(checkpoint); tempo_runtime_free(root); CHECK_U64(source.saves,source.releases);
}
static void boundaries_and_validation(void)
{
    const char *leaf_names[]={"leaf"},*wrapper_names[]={"wrapper"};
    model leaf={.timer=10}; tempo_runtime_t *child=runtime(leaf_names,1);
    OK(tempo_runtime_bind(child,0,&adapter,&leaf)); OK(tempo_runtime_start(child,tempo_event_policy(),NULL));
    tempo_runtime_t *root=runtime(wrapper_names,1); attach(root,0,child,0); OK(start_root(root));
    CHECK(tempo_runtime_run(root)==TEMPO_COMPLETE); CHECK_U64(leaf.count,0); CHECK_U64(tempo_runtime_peek(root)->receive.time,10);
    tempo_capabilities_v2_t caps; OK(tempo_runtime_capabilities(root,0,&caps)); CHECK(!(caps.features&TEMPO_FEATURE_RESTORE_COMPLETE));
    tempo_scope_t *unsupported=NULL; CHECK(tempo_scope_begin(root,&unsupported)==TEMPO_ERR_UNSUPPORTED); CHECK(!unsupported);
    tempo_runtime_free(root);
    model cycle={.timer=0,.cycle=true}; child=runtime(leaf_names,1);
    OK(tempo_runtime_bind(child,0,&adapter,&cycle)); OK(tempo_runtime_start(child,tempo_event_policy(),NULL));
    microstep_limit=3; root=runtime(wrapper_names,1); microstep_limit=100;
    attach(root,0,child,0); OK(start_root(root));
    CHECK(tempo_runtime_run(root)==TEMPO_ERR_NON_CONVERGENT); CHECK(strstr(tempo_runtime_error(root),"parent microstep limit"));
    CHECK_U64(cycle.count,4); CHECK_U64(cycle.seen[3].time,0); tempo_runtime_free(root);
    model inside={.timer=3},outside={.timer=7}; child=runtime(leaf_names,1);
    OK(tempo_runtime_bind(child,0,&adapter,&inside)); OK(tempo_runtime_start(child,tempo_event_policy(),NULL));
    const char *duplicate_names[]={"leaf","wrapper"}; root=runtime(duplicate_names,2);
    OK(tempo_runtime_bind(root,0,&adapter,&outside)); attach(root,1,child,0);
    CHECK(start_root(root)==TEMPO_ERR_CONFIG);
    CHECK(strstr(tempo_runtime_error(root),"unique")); CHECK_U64(inside.count,0); CHECK_U64(outside.count,0);
    tempo_runtime_free(root);
    model ingress={.timer=TEMPO_TIME_NEVER}; child=runtime(leaf_names,1);
    tempo_payload_t value={.type=TEMPO_TYPE_INT64,.scalar.i64=1};
    OK(tempo_runtime_inject(child,0,0,tempo_tag(4,0),&value));
    OK(tempo_runtime_bind(child,0,&adapter,&ingress)); OK(tempo_runtime_start(child,tempo_event_policy(),NULL));
    root=runtime(wrapper_names,1); attach(root,0,child,0);
    OK(tempo_runtime_inject(root,0,0,tempo_tag(4,0),&value));
    CHECK(start_root(root)==TEMPO_ERR_CONFIG);
    CHECK(strstr(tempo_runtime_error(root),"colliding")); CHECK_U64(ingress.count,0); tempo_runtime_free(root);
}
int main(void)
{
    normalized flat[8],nested[8]; unsigned count=run(false,0,flat);
    const unsigned depths[]={0,5,62};
    for (unsigned level=0;level<3;level++) {
        CHECK_U64(run(true,depths[level],nested),count);
        for (unsigned i=0;i<count;i++) {
            CHECK_I(tempo_semantic_key_compare(&flat[i].key,&nested[i].key),0);
            CHECK_I(tempo_tag_cmp(flat[i].production,nested[i].production),0); CHECK_I(flat[i].value,nested[i].value); CHECK_U64(flat[i].cause,nested[i].cause);
        }
    }
    for (unsigned delay=0;delay<=2;delay+=2) {
        exported_output(false,delay,flat); exported_output(true,delay,nested);
        for (unsigned i=0;i<6;i++) {
            CHECK_I(tempo_semantic_key_compare(&flat[i].key,&nested[i].key),0);
            CHECK_I(tempo_tag_cmp(flat[i].production,nested[i].production),0);
            CHECK_I(flat[i].value,nested[i].value); CHECK_U64(flat[i].cause,nested[i].cause);
        }
    }
    conservative_root=true;
    for (unsigned level=0;level<3;level++) {
        CHECK_U64(run(false,0,flat),5); CHECK_U64(run(true,depths[level],nested),5);
        for (unsigned i=0;i<5;i++) {
            CHECK_I(tempo_semantic_key_compare(&flat[i].key,&nested[i].key),0);
            CHECK_I(tempo_tag_cmp(flat[i].production,nested[i].production),0);
            CHECK_I(flat[i].value,nested[i].value); CHECK_U64(flat[i].cause,nested[i].cause);
        }
    }
    for (unsigned delay=0;delay<=2;delay+=2) {
        exported_output(false,delay,flat); exported_output(true,delay,nested);
        for (unsigned i=0;i<6;i++) {
            CHECK_I(tempo_semantic_key_compare(&flat[i].key,&nested[i].key),0);
            CHECK_I(tempo_tag_cmp(flat[i].production,nested[i].production),0);
            CHECK_I(flat[i].value,nested[i].value); CHECK_U64(flat[i].cause,nested[i].cause);
        }
    }
    modeled_input(0); modeled_input(2); conservative_root=false;
    tree_restoration(); tree_state_cleanup(false); tree_state_cleanup(true); partial_tree_scope();
    modeled_input(0); modeled_input(2); boundaries_and_validation();
    for (unsigned i=0;i<nplans;i++) tempo_plan_free(plans[i]);
    return TEST_RESULT();
}
