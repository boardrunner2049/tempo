# Roadmap

The runtime implementation assignment supersedes the original phase ordering.
The native V2 event, conservative, numerical, adaptive, periodic and hybrid
mechanisms and local composite profiles are exercised by the current suite;
[the implementation inventory](runtime_inventory.md) records their evidence and
remaining combinations. M5 native conservative process coordination now has
loopback multi-worker and broker-hierarchy evidence; the V2 configuration layer launches/reaps the same native endpoints. Only
loopback deployment has been tested; multi-host measurements are unavailable. The local Time Warp event profile
now demonstrates rollback/cancellation/GVT and provisional model outcomes;
real FMI/FastDyn profiles and public external-policy builds have executable
evidence. Final acceptance/support audit, FastDyn plugin configuration and
delivery measurements remain required; they are not excluded from scope.

The phase descriptions below preserve the earlier project history. Historical
Python-driven FastDyn demonstrations are not evidence for the assignment's
required native FastDyn-owned adapter. Current capability claims must follow
the tested V2 profile rather than the older milestone labels.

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

## Phase 3 — Observability infrastructure (mostly done)

Much of the mechanism existed because phase 1 needed it. Since then:

- **`arg_mask`/`arg_value` are enforced at emit time.** They were compiled
  into the plan and never consulted, so a subscription's address filter was
  silently ignored and every matching *type* was recorded -- a trace that
  looked plausible and was orders of magnitude too broad. `tempo_trace_wants()`
  stays the cheap value-blind gate; `tempo_trace_emit()` is authoritative and
  applies the value match.
- **`cause` is populated by the scheduler** for `route_deliver`: the sequence
  of the `port_write` that produced the value, flagged with
  `TEMPO_EVF_HAS_CAUSE` so that record zero is distinguishable from "unknown".
- **`TEMPO_SUB_BREAK` is refused rather than ignored.** It was declared,
  stored in the plan and implemented nowhere. Stopping a participant on an
  event needs the participant to check subscriptions and return early, which
  no adapter does; the compiler now rejects it and Python raises.

Still missing:

- asynchronous trace writing, so a long run does not hold everything in memory
- richer `tempo-trace` output: per-participant timelines, and summaries
- `TEMPO_SUB_BREAK` actually implemented, which needs the same
  synchronizing-event mechanism as phase 6's first item

## Phase 4 — Process transport

The [native stream layer](../transport/README.md) now implements a versioned,
bounded, explicit-endian envelope and nonblocking partial IO. Native process
and loopback tests exercise it. Root/child forwarding brokers now preserve
producer metadata with bounded queues and diagnosed failures. Native worker
sessions and the public authority bridge now execute event/conservative leaves
through the existing runtime grant and routing mechanisms.
The codec alone does not enable process execution in runtime configuration.
Shared-memory optimization follows correctness and measured need.

## Phase 5 — FMI adapter

FMI is the right first real adapter because it exercises variable stepping,
early return, discrete events, and physical state. FMI semantics stay entirely
inside the adapter; the scheduler continues to see only participants.
The [native scalar profile](../adapters/fmi/README.md) now loads FMI 3 FMUs,
handles discrete boundaries and optional state, and runs a repository FMU plus
the external Reference-FMUs Dahlquist. It remains a deliberately limited profile.

## Phase 6 — FastDyn adapter

The [FastDyn-owned native profile](../integrations/fastdyn/README.md) now has live
exact-grant and positive early-stop/absolute-retarget evidence. Its source-only
conservative capabilities and unsupported input/restoration cases are explicit.
The following Python demonstrations are historical and do not substitute for
that native execution path.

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

## Phase 7 — Multi-firmware demonstration ✅

`examples/fastdyn/rlc_shared_demo.py`: two independent FastDyn guests and one
RLC circuit that tempo owns, with A driving the pin and B reading the
capacitor. B's own pin is left unconnected, so B physically cannot influence
the circuit — which is what makes everything B observes attributable to A
through the physics. Measured: B read 418, 1154, 1766, 2181 mV over 12 ms.

This is the configuration the design document opens with, and it needed the
two preceding pieces. `rlc_pair_demo.py` established that two guests hold one
logical clock with zero skew; `rlc_tempo_demo.py` provided a model tempo owns.
Neither alone is enough — two guests with private FMUs share a clock but have
no shared state to meet in.

The causal chain is recovered from the trace afterwards rather than printed as
it happens, which is what phase 8 is really about:

```
   200us  firmware_a   wrote     pin = 3.3000 V
   400us  rlc          received  firmware_a.pin -> rlc.supply
   600us  rlc          wrote     voltage = 0.0062 V
   800us  firmware_b   received  rlc.voltage -> firmware_b.sensor
```

What remains on this axis is scale rather than mechanism: more than two guests,
and a model more interesting than two states. The binding cost is that tempo
advances participants sequentially within a window, so N guests cost N times
the wall time — see phase 4 and the split-phase `advance_to` note in the demo's
README.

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

## Runtime implementation scope

The runtime assignment supersedes earlier exclusions of Time Warp,
distributed conservative coordination and rollback. These are required work,
along with numerical coupling, semantic hierarchy and native simulator
adapters. They are not implemented merely because they appear on this roadmap.
See [runtime_inventory.md](runtime_inventory.md) for the milestone map and
behavioral evidence. Distributed Time Warp remains an unsupported combination
until a consistent distributed commitment protocol is implemented.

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
