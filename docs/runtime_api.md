# Versioned native runtime: current contract

The new public entry point is `tempo_runtime_new()` in `tempo/runtime.h`.
The legacy `tempo_scheduler_*` API retains its original structure layouts and
value-slot behavior. It rejects plans selected for a V2 policy or containing
explicit V2 communication. Conversely, the V2 event policy rejects legacy
value connections. There is no silent conversion between these interfaces.

This is an incremental implementation, not the completed runtime assignment.
The implemented V2 policies are the complete-registration event reference and
the native conservative profile described in [coordination.md](coordination.md).
Numerical input-view services, interval trials, transport and speculative
commitment are still required. Their capability
names do not constitute implementations. In particular, state serialization
is rejected until its operations and profile are supplied.

## Plans and selection

Use the existing federation compiler and indexed ports. Select `event` with
`tempo_spec_set_policy()` and connect with `tempo_spec_connect()`:

```c
tempo_connection_config_t connection = {
    TEMPO_V2_INIT(tempo_connection_config_t),
    .kind = TEMPO_COMM_EVENT,
    .sampling = TEMPO_SAMPLE_NONE,
    .delay = 0
};
tempo_spec_connect(spec, "source.out", "sink.in", &connection, NULL);
```

Physical delay is mandatory in the V2 descriptor (`NEVER` is rejected).
An event connection with a sample-hold rule is rejected. The compiled plan
retains kind, rule and delay; `tempo_plan_connection_config()` and the existing
explain output expose them. Legacy connections are explicitly labeled
`legacy_value_compatibility`. The event policy does not accept sampled routes.
A future numerical policy must implement their resolver before accepting them.

The runtime configuration supplies a positive work budget, microstep and
payload limits, pending-event limit, and half-open `[start,end)` interval.
Its end must agree with the compiled plan. Bind every participant, then call
`tempo_runtime_start(runtime, tempo_event_policy(), NULL)`. Selection must
match the compiled policy. For independently supplied policies, explicitly
select `external`; the runtime then validates that descriptor's requirements.

## ABI and ownership

All extension descriptors begin with `abi_version` and `struct_size`.
`TEMPO_V2_INIT(type)` initializes these. Version 2 currently requires the exact
structure size; incompatible versions/sizes are errors, not guessed layouts.
CFFI declarations are generated from the public headers into a checked-in
literal. Package import does not require a compiler. Layout tests compile a
public-header probe and compare every field offset and structure size.

The runtime borrows its immutable plan until `tempo_runtime_free()`. It copies
adapter/policy descriptors. A successful bind transfers responsibility for one
`destroy(self)` call, even after partial initialization. A failed bind does not
transfer ownership. Callback configuration/self resources must live until that
call. Each adapter receives a persistent borrowed context; it must not replace
slot arrays, byte pointers or their capacities.

Payloads are typed. Scalar payloads have no byte pointer or byte size. Byte
payloads are copied by inject, schedule and emit before return. A callback's
message and byte view are borrowed for that callback. The queue, input slots
and committed records each have independent storage where needed. Oversize,
missing or malformed payloads fail; nothing is truncated. Nonfinite floating
point values fail validation.

## Exact events

An adapter declares `EVENT` and `REGISTERED_WORK` and implements the event
callback. Registered work means every autonomous source of future work is
represented by scheduled timers or injected events. It does not describe an
opaque CPU or continuous integrator. Initialization can schedule a timer at
start; later timers must strictly follow their callback's cause tag.

`tempo_runtime_inject()` records external inputs before start and retains them
for reset. This event profile closes external ingress at start. Live external
input needs a separate bound/coverage protocol; it cannot enter this profile
without such a protocol.

In an event callback, `tempo_emit()` emits one occurrence per call. Writing a slot does not emit an
event. Two equal payloads remain two records and cause two callbacks. Event-callback emission must use the current callback's production tag. In a
validated advance callback, production can lie in its authorized interval, but
cannot exceed the actual reached result. Future event-callback production is
expressed by scheduling work, not by advancing a hidden model inside a callback.
A zero-delay modeled connection increments the microstep; positive delay uses
the later physical time at microstep zero. Overflow is an error.

Order is `(receive tag, lexical source-name rank, logical emission counter,
lexical destination-name rank, destination port)`. Logical counters are part of
restorable state. Transmission instances are unique allocations outside that
state. Host timing and registration order do not decide ties between named
participants. Causes refer to message instances. A wrapper routing hop must
not call emit merely to forward an existing event; hierarchy forwarding is
still to be implemented.

Callback effects stay private until the callback succeeds. Ignoring a failure
returned by an emission operation cannot make the runtime report success.
A failed callback's provisional effects are discarded; the run aborts because
its model state might already have changed. Successful event callbacks are
atomic, irreversible operations under the event-reference contract. Each
processed occurrence appears once in the accepted semantic records.

Events at end remain unexecuted. Events before end are processed in full key
order. Repeated zero-time reactions are bounded by the configured microstep
limit, with participant/connection/tag diagnostics.

## Policy lifecycle and public services

`tempo_policy_t` contains describe, validate, create, progress, reset and
destroy. Actual initialized capabilities may narrow the advertised features;
requirements are checked both before and after initialization. Policies receive
an opaque runtime, inspect its public plan/capabilities/clocks, and use public
services. `src/policies/event.c` includes only installed public headers and
uses `tempo_runtime_dispatch()` to perform atomic event work.

Progress processes at most the supplied work budget. `PROGRESSED`, `WAITING`
and `COMPLETE` are distinct from negative errors. `tempo_runtime_run()` stops
on WAITING rather than reporting completion or spinning. The event reference
has fully registered, closed inputs and therefore needs no waiting state.

## State and diagnostics

A participant checkpoint owns an adapter token plus input/output slots,
provenance, clocks and logical emission counter. Complete restoration requires
save, restore and release callbacks as well as the explicit capability.
`tempo_checkpoint_release()` releases both ownership layers. Runtime reset and
destruction release forgotten live checkpoints before destroying adapters.

Local snapshots exclude pending input records, transport identity allocation
and diagnostic history. Those are runtime knowledge, not model state. A local
restore cannot cross committed work, including another event at the same
physical tag. Numerical region trials additionally cover queues, views and policy trial state through `tempo/numerical.h`. Optimistic rollback uses the separate [history service](speculation.md), whose inbound knowledge survives restoration.

The diagnostic buffer is optional and bounded; dropped records are counted.
Disabling it does not disable event delivery or change semantic results.
Accepted records are available through `tempo_runtime_committed_event()`.
Normalize transmission instances and numeric participant IDs when comparing
runs; `message.order` contains the stable semantic key. The [Time Warp policy](timewarp.md) delays these records until GVT establishes commitment.

## Executable evidence

```
.venv/bin/meson test -C build runtime python --print-errorlogs
python3 tools/generate_ffi_v2.py --check
```

`tests/test_runtime.c` links the public shared library and uses only public
headers. It checks identical events, ordered microsteps, bounded event cycles,
registration-order equivalence, half-open termination, reset/replay, payload
ownership/limits, failed callback publication, partial initialization cleanup,
checkpoint release and capability rejection. These cover parts of T04–T06,
T31, T34 and T35; they do not establish the remaining acceptance requirements.

## Conservative services

`tempo_runtime_request`, `tempo_runtime_grant` and `tempo_runtime_advance`
provide separate validated clocks. `tempo_runtime_enable_coordination` selects
a versioned bound provider; channel/stream services gate promises by receipt
coverage. See [coordination.md](coordination.md) for the supported pre-event
profile, positive-delay closure rule and native acceptance evidence. The new
operations preserve native execution; Python bindings configure/inspect them,
not service repeated callbacks.

## Numerical extension

`tempo/numerical.h` supplies owned sample views and complete native trial
save/rewind/accept/discard services. The public-only numerical director implements
Jacobi, Gauss–Seidel, both iterative variants and algebraic reevaluation.
See [numerical regions](numerical.md) for capability requirements, provisional
visibility, ownership, executable commands and current profile restrictions.

## Periodic extension

`tempo/periodic.h` installs checked integer period/phase activations into the
shared queue. Adapters implement `activate` separately from exact `event`
reactions and advertise the actual `PERIODIC` capability. The public-only
periodic policy supports explicit constant holding between rates and immediate
exact-event reactions between ticks. See [periodic execution](periodic.md) for
its before-instant sampling convention, ownership and validation boundaries.

## Hybrid extension

`tempo/hybrid.h` combines complete region restoration with numerical exchange
and exact event dispatch. Advancing adapters must implement the separately
declared `BOUNDARY_EVENTS` discovery contract. `tempo_schedule_at` preserves
the production time of an internally discovered boundary; it does not change
the grant or conceal an overrun. Owned effect views compare semantic histories
across numerical trials without confusing replacement transmission IDs. See
[hybrid execution](hybrid.md) for lifecycle, restrictions and tested commands.

## Enclosing execution ceilings

`tempo_runtime_set_limit(runtime, time)` sets a pre-event execution ceiling
without changing the configured run end. It is initially the run end. Public
dispatch, numerical trial and conservative grant services enforce it. Existing
policies return `TEMPO_WAITING` at a temporary ceiling; raising the ceiling
resumes their saved policy state and existing queues. `tempo_runtime_at_limit`
distinguishes a reached ceiling from a wait on unresolved input dependencies.
It accounts for unfinished continuous participants, pending events and active
trials/grants. Registered event participants need no fabricated clock advance.

An event exactly at the ceiling remains pending, including microstep zero.
Continuous state can reach the pre-event state there. Requests may exceed the
ceiling, but grants cannot; requested/granted/reached fields stay distinct.
Changes are allowed between progress calls with no active callback, trial or
outstanding grant. A new ceiling cannot precede reached state or include an
already committed reaction at its excluded endpoint. Invalid changes return an
error and preserve the old ceiling. Reset preserves the ceiling but resets model
and policy execution normally. Limits are local authorizations, not output-bound
promises or permission to discard history.

`tests/test_limits.c` exercises all current policy families, adaptive trial
suspension, exact endpoint deferral, resumption, reset and request/grant identity.
This service is a prerequisite for child directors; it does not by itself supply
composite boundary routing, child-state checkpoints or a semantic hierarchy.

## Provisional child-runtime state

The `tempo_scope_*` service in `tempo/state.h` lets an enclosing trial retain a
complete local director checkpoint across locally accepted steps and event
reactions. A scope saves each participant, its numerical input/output storage
and provenance, boundary-discovery readiness, clocks and logical emission
counters; it also owns a copy of the pending queue and a policy-state token.
It saves the execution ceiling, completion state and semantic-record prefix.
Optional public policy `save_state`, `restore_state`, and `release_state`
callbacks must be supplied together. The descriptor size and CFFI declarations
were updated together; this remains the development V2 ABI.

Event and numerical/hybrid directors implement these callbacks. Numerical
snapshots require an idle boundary and retain immutable configuration/order
references for the policy lifetime. Rewinding a scope first discards active
numerical trials, then restores director/model state and the saved pending work.
This can undo a locally finished run. Scope nesting is bounded to 64. Acceptance and discard require the top scope.
An explicit ancestor rewind invalidates younger scope tokens before restoring
that ancestor; this is needed when a new input precedes a younger checkpoint. Rewind retains its token for another
attempt, acceptance releases it, and successful discard restores and releases
it. Failed discard retains the token for retry or reset/destruction cleanup.

Local acceptances remain provisional under any enclosing scope: committed
clocks remain fixed and committed-event accessors expose only the preceding
prefix. An inner acceptance does not expose its records. Outermost acceptance
publishes the retained records once and advances the committed clocks. A
locally returned `COMPLETE` is therefore provisional until scope acceptance.
Diagnostic events carry their scope trial ID; diagnostics and transport-instance
allocation are never restored. Logical event counters are restored, so replay
has the same semantic order but replacement sends get fresh transmission IDs.
Scope storage contributes to retained/peak state bytes and is released on
acceptance, discard, reset and destruction, including partial construction.

Ordinary injection after start remains prohibited. Explicit routed ingress
inside a scope uses a retained ledger outside rollback snapshots, described
below. This is not a Time Warp implementation. Conservative
channel promises and periodic director state are not yet restorable through
this service; scope creation rejects them with a policy diagnostic. A child
missing complete restoration or staged effects is identified before execution.
Composites must not advertise complete restoration beyond these actual services.

`tests/test_scopes.c` checks event replay with pending self-events, nested
acceptance/discard, private committed records, restored local completion,
fixed/adaptive numerical and hybrid state, interrupted adaptive trials, fresh
transmission identities, reset/destruction, capability rejection and the depth
limit. Boundary port mapping and live parent ingress remain separate M4 work.

## Routed input retention

`tempo_runtime_receive` accepts an existing exact message into an open local
scope. The caller supplies the current receiver epoch and mapped destination
participant/port. The original source/connection identifiers, instance, cause,
production/receive tags, origin epoch/sequence and semantic key are retained.
`TEMPO_MESSAGE_ROUTED` identifies source IDs from another runtime. This routing
hop adds neither physical delay nor a microstep. Payload bytes are copied.

Receipt records live outside snapshots. A new receipt sets a pending-ingress
condition: policy progress returns WAITING, and direct dispatch/trial acceptance
cannot bypass recovery. The caller rewinds an enclosing scope whose saved state
and semantic prefix precede the new input. Rewind rebuilds pending work from the
saved queue plus every input received since that checkpoint. It also restores a
locally finished director to runnable state when relevant work is now pending.
A too-recent checkpoint returns a time-regression error without losing the input;
an explicit ancestor rewind can select an earlier valid checkpoint.

Duplicates are identified by transmission instance and checked against the
retained immutable record. An identical duplicate changes no state; conflicting
reuse is a contract error. Different instances with the same payload remain
separate occurrences. The caller must supply semantic keys from a common
configured identity space; key collisions are rejected instead of using arrival
order. Native transmission IDs now use a process-wide checked atomic allocator,
so independently constructed child runtimes cannot allocate the same instance.
This counter never determines semantic ordering and never rewinds. It is only
a single-process namespace, not a distributed identity allocator.

Receipts are bounded by `max_pending`, contribute to retained/peak state bytes,
and remain available for deduplication until reset/free. An exhausted retention
budget fails explicitly. Reset invalidates the receiver epoch and clears the
ledger; stale-epoch receipts have no effect. The sender's epoch is separate and
remains in the message. Provisional positive inputs are rejected until an
explicit cancellation ledger is supplied. This service currently requires an
open scope and supports neither conservative channel promises nor process
transport by itself.

`test_ingress.c` exercises receipt after provisional execution, receipt during a
numerical trial, restore/replay with newly acquired inputs, owned bytes,
ancestor recovery, unchanged event identity/tags/key, same-valued occurrences,
duplicate handling before and after acceptance, epoch reset, resource limits,
semantic-key collisions and malformed/provisional-message rejection. Event and hybrid [composite profiles](composition.md) expose boundary maps. Registered-event composites route root ingress to retained leaf ledgers and restore the whole tree.

## Event director adapters

The `EVENT_DIRECTOR` capability adds borrowed pending-event inspection and one
bounded local progress operation to the adapter descriptor. Parent runtime
selection compares child semantic keys with its own queue; the completed record
must match the selected occurrence. `tempo_runtime_progress_budget` supplies an
explicit work budget without changing the child configuration. Descriptor sizes,
CFFI and Python capability flags change together. See [event composites](composition.md#registered-event-hierarchy)
for implemented input/output boundaries, tree scopes, and remaining mixed-mode
work. `tempo_runtime_last_execution_event` returns the latest executed reaction,
including a labeled provisional record. Its borrowed lifetime ends at the next
mutation; it cannot be used as a committed output sink.

## Delegated hybrid event boundaries

`tempo_runtime_delegate_events` configures a started, unadvanced local hybrid
runtime to defer exact reactions to an enclosing director. The local numerical
policy still advances and restores trials, discovers autonomous boundaries, and
brings every participant to the common pre-event state. It returns `WAITING`
with the original occurrence visible through `tempo_runtime_peek`. A known timer
and an event discovered by early return use the same boundary interface. This
mode supplies no conservative lookahead promise; the enclosing policy must
still establish valid grants or restorable trials.

The enclosing director authorizes one occurrence with
`tempo_runtime_dispatch_boundary(runtime, pending->receive)`. The tag must match
the least pending event exactly, every local participant must have reached and
closed discovery at that physical time, and the boundary must not exceed the
execution ceiling. Unlike ordinary half-open dispatch, this explicit operation
can consume a reaction at the temporary ceiling. It never changes the ceiling
or adds physical time. The configured run end remains half-open: an event at
`end` is rejected even by explicit boundary dispatch.

Ordinary `tempo_runtime_dispatch` returns `WAITING` in delegated mode. After
an authorized reaction, discovery reopens; call local progress or probe every
participant before authorizing the next reaction. This preserves same-time
microstep order without treating a numerical zero-duration step as an event
operation. The delegation setting is configuration, retained across reset and
scope restoration. Scope execution records remain provisional, and restoring
and replaying a reaction allocates fresh transmission instances for its outputs.

`test_hybrid.c` exercises registered and discovered boundaries at 0.3 s, an
explicit reaction at a temporary ceiling, unchanged deadlines, repeated
same-time reactions, wrong-tag rejection, half-open run-end rejection, reset,
and scope replay. It resumes continuous evolution to `x=0.7` at 1 s. The public
operations are used by the [hybrid composite adapter](composition.md#hybrid-child-directors).
Its hierarchy tests additionally exercise transparent boundary routing and
transactional trial exports across directors.

Python native factories may return `NativeInstance(shutdown=...)` for setup-owned
resources such as guest processes. This callback is invoked once after final run
completion/failure, or during close/partial setup cleanup; partial runs keep the
resources. It must finish cleanup within a bounded time. Native participant state
still belongs exclusively to the C runtime after bind, and `release` owns it
before bind. Shutdown does not run per event/step and must not implement simulator
execution. Cleanup attempts continue for other instances if one hook fails.
