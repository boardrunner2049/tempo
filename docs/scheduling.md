# Scheduling

The scheduler is the federation's logical-time authority. It decides who runs,
until when, and when values become visible.

## Logical time

Logical time is an unsigned nanosecond count. It is never derived from
wall-clock time, host thread scheduling, or sleeping. It is monotonic, and a
participant that moves backwards is a reported error, not a tolerated
approximation.

Events that fall at the same logical time are ordered by a **microstep** index
rather than by inventing artificial offsets. The pair `(time, microstep)` is a
**tag**, and it is the scheduler's real clock:

```
(10ms, 0)
(10ms, 1)
(10ms, 2)
(11ms, 0)
```

Physical time does not advance during microsteps.

## One window

`tempo_scheduler_step()` executes one communication window:

1. **Communication point at `now`.** Every value whose delivery time has
   arrived becomes logically visible. Same-time propagation then iterates
   until quiescent.
2. **Choose the window limit.** Bound the policy quantum by the run limit.
3. **Advance the frontier.** Before each adapter call, derive production
   bounds from unfinished inputs and upstream contracts. Clamp that
   participant's grant by queued deliveries and incoming production bounds
   plus physical delays. Register its outputs before issuing another grant.
4. **Advance `now`** to the minimum live participant time (subject to the
   historical blocked-source behavior documented below).

The minimum clock in step 4 does not undo an overrun. Safety must be established
before each irreversible adapter call in step 3.

## Production bounds

Without an explicit promise, a producer may next emit at its reached time.
Its reached time plus connection delay is therefore an open incoming bound.
The receiver can integrate up to that boundary with its old input, but cannot
pass it. Queued deliveries constrain the receiver independently, including
outputs emitted earlier in the current scheduler call.

`TEMPO_CAP_AUTONOMOUS_BOUND` is stronger than `PREDICT_NEXT`. It declares that
`next_event_time()` bounds all autonomous output production. Earlier output
may only respond to an input, never precede that input. Unconsumed delivered
input must be included as unfinished activity. Infinity means no autonomous
work; it does not mean there are no possible input-triggered outputs.

The runtime derives bounds by monotone minimum relaxation over all incoming
connections, adding only their modeled delays. It includes pending inputs,
and recomputes before every grant. Already used promises are retained to
check output production; an output below its promise aborts with a contract
error. The mock echo participant implements this contract from its script
cursor and unconsumed input generations. The scheduler never tests adapter
names.

This permits the existing known-activity mock feedback loops to reach their
next boundary. Opaque zero-delay cycles have no such permission and report
an unresolved dependency after a bounded number of attempts. The diagnostic
identifies a connection, its participants and the stalled time. No synthetic
delay or arbitrary smaller quantum is introduced.

The legacy value API computes boundary state before input application and
uses separate input notification/same-time callbacks. It cannot express the
full phase, closure, event-batch and sampled-interval contracts required by
the new runtime assignment. In particular, this repair does not make scalar
slots into an exact-event queue. The versioned interface migration remains
listed in [runtime_inventory.md](runtime_inventory.md).

The regression `tests/test_causality.c` verifies deliveries at 300000,
500000 and 1300000 ns, with final integrals 1700000, 1500000 and 700000.
Both registration orders pass, misleading predictions do not authorize
progress, and false production promises fail explicitly.

## Delays

Every connection has a delay. A connection that does not declare one gets the
spec default, which is the quantum. That default is not arbitrary: with
`delay >= quantum`, a value produced anywhere inside a window cannot be needed
inside that same window, so a participant that already ran to the boundary has
not missed anything.

```python
sim.connect(a["out"], b["in"])                 # delay = quantum
sim.connect(a["out"], b["in"], delay="50us")   # explicit
sim.connect(a["out"], b["in"], delay=0)        # same-time
```

## Early return, and what a timestamp means

`advance_to(T)` means *execute without advancing beyond T*. Reaching `T` is not
required:

```
Scheduler requests:   advance_to(10ms)
Participant stops at: 7.3ms, reason = EVENT
```

This is the scheduler trap. A firmware participant runs instructions, memory
accesses, and MMIO freely, and returns only when something happens that
another participant can observe.

That matters for timestamps. An output written during `advance_to(T)` is dated
at the participant's `reached_time`, because that is the latest instant the
scheduler can prove the value existed by. So:

- A participant that **traps out** the moment it produces a value gets an exact
  timestamp.
- A participant that runs to the end of its window gets its outputs dated at
  the window boundary, and the effective delay is `delay` plus up to one
  quantum.

If precise causal timing matters for a given interaction, the producing
participant should trap. That is a choice about which events are
*synchronizing*, which is the same choice discussed in
[`observability.md`](observability.md).

## Blocked participants

`TEMPO_BLOCKED` means "I cannot progress until I receive new input". It is not
a failure, and the scheduler acts on it in two narrow ways.

**A blocked participant with no input ports does not pin global logical time.**
Nothing can ever reach it, so holding the whole federation at its clock buys
no correctness. Without this, a participant that always stops short of its
target — an emulator that only halts on a coarse boundary, say — would pin
logical time forever once the remaining window shrank below its margin.

**A window in which every live participant is blocked, with nothing in
flight, ends the run.** There is no future in which anything happens, so the
run is complete: `finished` becomes true and `now` reports the last instant
actually reached, which may be short of `end_time`. That is the truthful
answer, and it is better than spinning.

The exception is deliberately narrow. A blocked participant that *does* have
inputs must still hold time back: it is waiting for one of them, and letting
`now` pass it would mean delivering a value it should not see yet. And a
participant that stops making progress *without* declaring `BLOCKED` still
trips the stall detector, which is the diagnostic that matters for a
genuinely wedged federation.

## Predicting the next event

A participant that advertises `PREDICT_NEXT` is asked for its next externally
relevant time, and the scheduler lowers the horizon to meet it. The trap then
lands exactly on a boundary instead of interrupting a window:

```python
Mock("a", script="3500us:trap")                  # early_returns == 1
Mock("a", script="3500us:trap", predict=True)    # early_returns == 0
```

Most QEMU-backed participants cannot predict, which is why the mock does not
advertise it by default.

## Same-time iteration

At a communication point, if any zero-delay connection exists, the scheduler
loops:

1. Deliver everything due at `now`.
2. Notify participants whose inputs changed.
3. Bump the microstep and let same-time-capable participants recompute at
   `now`.
4. Repeat until nothing new is delivered.

The loop is bounded by `max_microsteps`. A zero-delay cycle whose values keep
changing — feedback with gain above one, say — hits that bound and reports
`TEMPO_ERR_NON_CONVERGENT` with the time it gave up at. A hang would be worse
than an error.

Two capability requirements are checked before the run, not during it:

- the **destination** of a zero-delay connection must advertise
  `SAME_TIME_ITER`, otherwise it cannot re-evaluate within an instant;
- the **source** must advertise `EARLY_RETURN` or `PREDICT_NEXT`, otherwise it
  could run past the instant it produces the value.

## Execution order and dependency structure

The compiler builds two graphs.

The **dependency graph** contains every connection. It says who can eventually
affect whom, and it is what a future causal-slicing pass needs.

The **same-time graph** contains only zero-delay connections. A delayed
connection cannot force two participants to agree on a value at one instant,
so it cannot create a same-time cycle. Strongly connected components are
computed on the same-time graph, numbered in topological order, and the
execution order is "components in order, members by id". Where two components
are unordered relative to each other, the smaller id goes first, so the order
is a property of the compiled federation and never of the host.

```python
plan.execution_order      # ['source', 'middle', 'sink']
plan.components           # [['source'], ['middle'], ['sink']]
plan.cyclic_components    # the ones that actually need microsteps
```

## Determinism

Given identical deterministic participants and identical inputs, repeated runs
produce identical logical behaviour — the whole event stream, not just the
final values. Ordering comes from stable ids and sequence numbers:

- participants advance in the compiled execution order;
- deliveries are ordered by `(time, connection_id, enqueue sequence)`;
- change detection compares value bytes, so it is exact even for NaN.

Host thread scheduling, PID order, pointer values, and hash iteration order
are never used as semantic ordering mechanisms. `tempo_scheduler_reset()`
returns the federation to its initial state, and the trace of the next run is
byte-identical to the first — which is what makes repeated execution useful
for analysis and, eventually, fuzzing.

## Policy

`conservative` is the only policy in the legacy API, and it is a fixed
communication window:

```toml
[scheduler]
policy = "conservative"
quantum = "100us"
```

Numerical, event, periodic, adaptive, hybrid and optimistic policies are
required by the current runtime assignment but are not implemented by this
legacy scheduler. Its single advance callback is insufficient for those
contracts. The versioned runtime implements those families through public operations; see [the support matrix](support_matrix.md) and [configuration](runtime_configuration.md).

## December repair regression follow-up

The legacy scheduler's same-instant budget now survives successive `step()`
calls even when every call queues another output. Queuing an effect does not
reset the no-progress counter; only advancing physical time does. The microstep
index also continues across repeated boundary closures. This prevents a repeated
early return at one physical instant from evading the convergence limit.

Before slot publication the receiver must be exactly at the delivery time and
still live. A violation reports source, destination, connection, production,
delivery, reached time and last grant. Notification outputs are harvested at
the same boundary before continuing; predictions are refreshed after notification.
No scheduling quantum or physical delay is changed.

`tests/test_repair.c` independently integrates expected piecewise-constant
histories. It covers the off-boundary pulse, mixed fan-out, zero/mixed/positive
chains, independent sources, positive-delay feedback, prediction invalidation,
finished source, inclusive legacy end boundary, split runs, reset and bounded
same-instant repetition. Every trajectory runs in both registration orders with
trace disabled, selective and default collection, comparing advance-call counts
as well as states and delivery histories. The existing `causality` cases retain
all three original integrals, misleading/violated predictions and unknown-cycle
rejection before positive-time advancement. V2 event runs retain their separately
documented half-open end convention.
