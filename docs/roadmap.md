# Roadmap

Phases follow the design document. Phases 1 and 2 are built; the rest is not
started, and this file says what "done" will mean for each so the boundary
stays honest.

## Phase 1 — Core scheduler ✅

Mock participants only, deliberately: the scheduler's semantics have to be
trustworthy before a real simulator can be blamed for anything.

- logical time as nanoseconds, with `(time, microstep)` tags
- participant registration and the `advance_to()` contract
- early return as a first-class outcome
- typed ports and slot arrays that participants read and write directly
- fixed-window conservative scheduling with horizon clamping
- deterministic ordering, verified by comparing whole event streams
- communication points and same-time iteration with a convergence bound
- `reset()`, verified to reproduce a run byte for byte
- a native trace ring buffer
- capability checks performed before the run rather than during it

## Phase 2 — Federation compiler ✅

- a mutable spec built from Python or TOML, compiled once into a plan
- participant, port, and connection ids resolved ahead of execution
- routing reduced to index arithmetic; no string lookup at runtime
- full dependency graph, plus a separate same-time graph
- strongly connected components, numbered topologically, giving a
  deterministic execution order
- validation with locations: missing participant or port, wrong direction,
  type mismatch, duplicate exclusive input, byte capacity, unknown policy
- subscriptions compiled into native trace filters
- benchmarks, so the effect of removing lookups is measurable rather than
  asserted

## Phase 3 — Observability infrastructure

Much of the mechanism exists because phase 1 needed it. What is missing:

- asynchronous trace writing, so a long run does not hold everything in memory
- `cause` populated by the scheduler itself, not only available to adapters
- subscription matching on `arg_mask`/`arg_value` enforced at emit time (the
  fields are compiled into the plan but only the coarse type and participant
  masks are consulted so far)
- richer `tempo-trace` output: per-participant timelines, and summaries

## Phase 4 — Process transport

A simulator-neutral protocol for out-of-process participants:

```
in:  INIT, ADVANCE_TO T, SET_INPUT, RESET, FINALIZE
out: READY, REACHED{time, reason}, OUTPUT, EVENT, ERROR
```

Start with a simple reliable control transport, then add shared-memory fast
paths where benchmarking shows they matter — not before. `transport/` holds
the intended shape: `local/`, `process/`, `shm/`.

## Phase 5 — FMI adapter

FMI is the right first real adapter because it exercises variable stepping,
early return, discrete events, and physical state. FMI semantics stay entirely
inside the adapter; the scheduler continues to see only participants.

## Phase 6 — FastDyn adapter (demonstrated, over the budget protocol)

A working demonstration exists in [`../examples/fastdyn/`](../examples/fastdyn/):
tempo drives a real FastDyn/QEMU guest as a co-simulation slave over the
patched QEMU's QMP virtual-time budget, with the guest as one participant
among several on a shared logical clock.

It needs no FastDyn code and links nothing — it speaks QMP over a socket — so
the dependency direction is not at issue. Three bugs in tempo were found by
attaching it; all are fixed with regression tests, and the demo's README lists
them.

`examples/fastdyn/rlc_demo.py` goes further: the firmware drives an RLC
circuit through a GPIO pin and reads the capacitor back, with tempo owning the
clock for firmware and physics together. The world plugin advances the circuit
on access, so tempo owns the physics clock transitively -- and the model's
final voltage matches the firmware's last sample, which is the check that the
coupling is real.

`examples/fastdyn/rlc_tempo_demo.py` goes further still: **tempo owns the
model too.** No world plugin is loaded; the circuit is a tempo participant,
the firmware reaches it through a mailbox in shared SRAM, and the coupling is
two compiled connections. The model was checked against the FMU it replaces
(2.3e-4 V over 100 recorded rows) and against a FastDyn-owned run, where the
residual is the coupling delay and scales linearly with it.

FastDyn also implemented an exact-stop budget mode in response to
`examples/fastdyn/fastdyn-request-exact-stop.md`, so the guest now halts
precisely on each deadline. The guard band goes to zero, the quantum has no
floor, and two guests hold zero skew by construction rather than by luck.

Still missing for a real adapter:
- **Synchronizing events out of the guest.** FastDyn should be able to trap
  out when firmware does something another participant can observe, rather
  than only running to the granted deadline. That is the scheduler-trap half
  of the design, and it is what makes the arrangement cheap.
- **Adapter-namespace events in tempo's trace.** FastDyn's observable events
  should flow into the trace without stopping the guest.
- **Reset.** The budget is monotonic and cannot rewind, so the participant
  cannot advertise `RESET`. Fixing that needs FMI state serialization, which
  is an open problem on the FastDyn side too.
- **Same-time (zero-delay) coupling.** Exact stops removed the jitter that
  used to make this impossible, but they are necessary rather than sufficient:
  a same-time connection needs the producer to stop *at* the instant it
  produces a value, and tempo can only ask FastDyn to stop at an instant it
  already knows about. Learning it means the synchronizing-event item above.
  In default budget mode the older limitation still holds -- stop points
  jitter by roughly ±150 us, so exchange instants are no tighter than the
  guard band.

## Phase 7 — Multi-firmware demonstration

Two firmware instances interacting through a shared physical model, with the
result deterministic even when host scheduling changes.

The pieces now exist separately. `rlc_pair_demo.py` schedules two guests on one
clock with zero skew, and `rlc_tempo_demo.py` provides a model tempo owns, which
is the shared state two guests could meet in — the pair demo's guests each have
a private FMU and so cannot interact. Connecting a second mailbox firmware to
one `RlcModel` is federation wiring rather than new mechanism, and it is the
obvious next step.

What it would still need care over: tempo advances participants sequentially
within a window, so two guests cost twice the wall time (see the demo's README
on why overlapping them is safe but needs a split-phase `advance_to`), and the
two firmwares would have to be given distinct mailbox files and sockets.

## Phase 8 — Dynamic analysis demonstration

Follow one actuator command from firmware A, through the physical world, to
the moment firmware B observes its effect. `examples/motor_and_sensor.py`
already prints a simple version of this from `port_write` and `route_deliver`
records; the phase is about doing it properly, with causal parents.

## Later, and deliberately not yet

**Schedule skeletons.** Many analysis and fuzzing workloads run the same
system repeatedly. Record the synchronization pattern on the first run,
compile it into a specialized schedule, and execute later runs against it with
guards that fall back to the generic scheduler when execution diverges. This
needs the generic scheduler to be correct and measured first.

**Causal federation slicing.** Use the dependency graph to work out which
participants can affect an analysis target over an interval, and avoid
synchronizing the ones outside that causal cone. The dependency information is
already preserved for this reason — `plan.dependents()` exposes it — but
nothing uses it yet.

## Non-goals for version 1

Optimistic Time Warp scheduling. Distributed cluster execution. Arbitrary
remote federation. GUI visualization. Rollback-based speculative simulation.
Full dynamic taint analysis. Python in the scheduling loop. Automatic
Modelica-to-device generation. Sophisticated real-time operation.

The first version is meant to be small, correct, fast, deterministic, and
observable.

## Known gaps in what is built

Worth knowing before relying on any of it:

- **One policy.** `conservative` with a fixed window. The participant API is
  `advance_to(deadline)` specifically so that event-driven, multi-rate, and
  adaptive policies can arrive without changing it, but none exist yet.
- **`snapshot`/`restore` are API only.** Declared, never implemented, and no
  participant advertises them. Federation-wide snapshots need every relevant
  participant to restore consistently, which is a phase in itself.
- **Subscription argument matching is not enforced at emit time.** See phase 3.
- **Single-threaded.** The scheduler runs participants in order on one thread.
  Concurrency belongs with the process transport, not before it.
- **`O(n²)` setup structures.** Fine for tens to hundreds of participants; the
  wrong shape for thousands. See [`benchmarks.md`](benchmarks.md).
- **Byte ports cap at 4096 bytes.** Larger messages are the shared-memory
  transport's job.
