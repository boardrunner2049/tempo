# Native conservative coordination

`tempo_conservative_policy()` uses the same public runtime services and event
records as the event reference. It contains no simulator-specific branches or
private includes. Select `conservative` in the compiled plan and pass a
versioned `tempo_conservative_config_t` to `tempo_runtime_start()`. Its window
limits requested work; it never modifies connection delay.

## Supported participant contracts

The native profile accepts complete-registration event participants and
variable-step participants that can stop before boundary reactions. A stepping
participant with inputs must also support exact event reaction and either
registered autonomous work or an intrinsic output-bound callback. This permits
an integrator with no autonomous events to advertise infinity while its actual
channel promises still account for upstream inputs. An opaque input-driven
cycle without a valid bound/restoration contract is rejected with its participant
and missing capability. This profile does not substitute smaller quanta or
fictional delays.

At the half-open end boundary all stepping participants receive a pre-event
grant. An adapter must not perform an autonomous event at end. Fixed-step
adapters that cannot honor arbitrary exact boundaries are rejected by this
initial profile; numerical sampled regions require their own compatible policy.

## Discovery and synchronization are separate

A versioned `tempo_bound_provider_t` supplies intrinsic production bounds.
The default calls `tempo_runtime_activity_bound()`, which uses the adapter's
`output_bound` operation or its minimal reached-time promise. Registered-work
participants have no hidden autonomous work, so their intrinsic bound is
infinity. Pending timers and incoming events still constrain them.

The intrinsic bound excludes autonomous output before its tag; upstream input
can trigger earlier output. The coordinator computes the minimum of intrinsic
bounds, pending input tags and propagated incoming bounds. It relaxes the
compiled graph until no earlier bound can propagate. Unknown discovery supplies
no permission beyond ordinary non-regressing reached time. A `next_activity`
prediction can shorten a request, but is never used as a producer promise.

For zero delay, production `(t,m)` maps to receive `(t,m+1)`. For positive delay
it maps to `(t+delay,0)`. A positive delay collapses production microsteps: closing
one production tag does not close that later receive instant, since production
at a later microstep of the same physical time can still arrive there. The
implementation therefore preserves an open receive endpoint unless all
production microsteps at that physical time were closed.

Every callback's effects are registered before its reached time is accepted
and before a dependent grant is computed. New effects are checked against
already issued channel promises. Violations abort rather than attempting to
repair an irreversible overrun.

## Data coverage

`tempo_stream_t` tracks a run epoch, original producer identity and contiguous
receipt prefix. Its bounded receive window can account for out-of-order receipt
notifications, but only registered effects may be acknowledged. An authority
must call `tempo_stream_seen()` before accepting a possibly duplicated frame
and call `tempo_stream_receive()` after registering its effect. Prefix and
receipt knowledge do not belong to participant rollback state.

`tempo_channel_t` borrows its producer stream. It retains applicable and pending
irrevocable bounds. A control report carrying coverage N does not become usable
until all original producer effects through N are accounted for. An effect
covered by a report is allowed to precede that report's bound. A newer effect
must respect every earlier applicable promise, including a promise still waiting
for coverage. A later report with a larger watermark cannot erase an earlier
promise violation. Retired receipt prefixes identify old duplicates without
keeping every old payload.

Promises and coverage are nondecreasing within an epoch. Stale epochs and
identical duplicate reports are distinguished from errors. Callers free channels
before their borrowed streams. The runtime allocates these ledgers only when a
policy enables coordination; the complete-registration event reference does
not allocate them.

These services are the accounting mechanism for future transport integration.
They do not by themselves implement worker processes, brokers or distributed
commitment. Native callbacks register effects and account receipts synchronously.

## Requests, grants and results

The public sequence is:

1. `tempo_runtime_request()` records a desired tag and new request ID.
2. `tempo_runtime_grant()` clamps it using applicable incoming promises, queued
   inputs, local known activity, resolution and the end boundary. It records a
   validated pre-event or closed-boundary grant. WAITING authorizes no advance.
3. `tempo_runtime_advance()` invokes the adapter with that exact outstanding
   grant and validates its request ID, reached tag, reason, phase and effects.

The three records remain separate in `tempo_runtime_clocks()`. A request for
10 ms can yield an 8 ms grant and a 7.3 ms early return. No timestamp is rewritten
to the desired or granted endpoint. An outstanding grant cannot be replaced,
and a stale request cannot complete a newer operation. A local checkpoint
cannot revoke an outstanding irreversible grant.

The adapter's advance callback has a positive physical duration. Events use the
separate event callback. Advancing to a boundary with phase PRE_EVENT computes
the state before its reactions. Completing an event requires closure, not
merely an open lower bound equal to that event's tag.

The reference dispatcher uses a conservative global semantic order. It first
brings relevant continuous execution to a valid pre-event state and waits for
all channels to exclude additional events at or before the selected tag. This
is deliberately more restrictive than a parallel LP dispatcher. It establishes
ordered semantic records without making network or registration order a tie
breaker. It can be optimized later while retaining the same acceptance results.

Blocked callbacks do not mean successful termination. Work is bounded by the
policy budget; a persistent local inability to progress produces a diagnostic
naming the pending boundary and dependency. Completion requires no event before
end and every advancing participant at end or permanently finished. No worker
transport is currently active that could resolve a local impossible wait.

## Evidence

```
.venv/bin/meson test -C build coordination runtime --print-errorlogs
./build/examples/native_events --conservative
```

`test_coordination.c` ports the source/integrator reproduction to V2. It tests
all three physical delays, both registration orders, truthful bounds, a late
prediction, reset/replay, supported known cycles and rejected opaque cycles.
It also tests coverage gaps, open/closed equality, stale/duplicate reports,
non-retractable promises, distinct request/grant/result fields, overshoot,
false promises and impossible blocked waits.

The unchanged event counter adapters in `test_runtime.c` run under both event
and conservative policies with identical normalized semantic keys. The native
example also runs under either policy. This does not establish distributed
conservative support, which still requires the worker/broker implementation.


Registered-event hierarchies use the same coordinator and bound provider.
Child pending work independently constrains provider promises, and compiled
routes identify the modeled connection owner for validation and publication
coverage. See [conservative registered-event trees](composition.md#conservative-registered-event-trees)
for the supported profile and executable evidence. Advancing hybrid children
remain rejected until an external grant/bound derivation is supplied.
