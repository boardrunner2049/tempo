# Architecture

tempo has two planes, and the boundary between them is the most important
line in the project.

```
              Python / TOML
                    |
            configuration + setup
                    |
                    v
     =============================
            Native Runtime
     =============================
                    |
               Scheduler
                    |
        participants + communication
```

Python is the **control plane**: it declares experiments, compiles them,
inspects plans, and reads traces. Native code is the **execution plane**:
logical time, scheduling, routing, and event recording. Python never runs
inside the scheduler's loop.

## Module map

| Path | What lives there |
| --- | --- |
| `include/tempo/` | The public C API. Nothing outside this directory is part of the ABI. |
| `src/runtime/`, `src/policies/` | Versioned registry/exchange services and public-only event, conservative, numerical, periodic and hybrid policies; see [runtime_api.md](runtime_api.md). |
| `src/state/`, `src/coordination/` | Owned local checkpoints and region trials, checked grants, replaceable bound discovery and coverage ledgers. |
| `src/scheduler/` | The scheduler: windows, horizons, communication points, microsteps. |
| `src/federation/` | The federation compiler: spec → validation → plan, plus dependency analysis. |
| `src/routing/` | The delivery queue: values in flight between participants. |
| `src/trace/` | The native trace ring buffer. |
| `adapters/mock/` | A scriptable mock participant, and the reference for what an adapter looks like. |
| `adapters/fmi/` | Optional native FMI 3 scalar loader, state machine and state ownership; uses public Tempo interfaces. |
| `src/transport/`, `transport/` | Native wire codecs, bounded stream peers, forwarding brokers, request ledgers and leaf worker executor, native process sessions and the authoritative process bridge. |
| `python/tempo/` | The control plane: cffi bindings, `Simulation`, TOML front end, trace reader. |
| `tools/tempo-trace/` | Native trace converter: text, JSONL, CSV, Chrome trace. |
| `tests/` | C tests (`test_*.c`) and Python tests (`test_*.py`), both run by `meson test`. |
| `benchmarks/` | Scheduler overhead measurements, built by default. |

## The abstraction boundaries

The legacy scheduler understands logical time, participants, dependencies,
communication points, events, ordering, and synchronization. It does **not**
understand QEMU, firmware, FMI, physical modelling, or Modelica. It sees only

```c
participant->advance_to(target_time)
```

An **adapter** understands how to control one kind of simulator, and translates
`advance_to(T)` into whatever that simulator requires. Adapters may define
their own event types in their own namespace, so the trace infrastructure
carries FastDyn- or FMI-specific detail without the scheduler learning about
it.

Dependency direction is one-way:

```
FastDyn ---> tempo
tempo -X-> FastDyn
```

## What the compiler removes from the hot path

Configuration is compiled once. A connection written as

```toml
from = "controller.motor"
to   = "world.motor"
```

becomes a pair of indices, so routing at runtime is

```c
input_slots[3] = output_slots[17];
```

with no string lookup, no hash table, and no type dispatch. Everything that
can be wrong about a configuration — a missing participant or port, a type
mismatch, two writers into one input, an unknown policy — is rejected before
the run, with a location the front end can point at.

## Slots are plain memory

A participant reads and writes `tempo_slot_t` arrays directly. There is no
function call per value. The legacy layout remains ABI-stable. Its byte pointers are process-local;
raw slots cannot be serialized or copied between processes. A transport must
encode payload fields and construct local views, or use explicit shared-memory
offsets with ownership tracking.

`tempo_slot_t::generation` is the participant-visible signal that an input
carries a new value: detecting a changed input costs one integer compare, not
a callback.

## Further reading

- [`scheduling.md`](scheduling.md) — the conservative policy, and why it is sound
- [`observability.md`](observability.md) — events, subscriptions, traces
- [`adapters.md`](adapters.md) — writing a participant
- [`configuration.md`](configuration.md) — the Python and TOML surfaces
- [`roadmap.md`](roadmap.md) — what is built and what is next

## Versioned extension work

The V2 adapter, exchange, runtime, policy, coordination and state headers are
additive. They do not reinterpret the legacy ABI. See
[runtime_api.md](runtime_api.md) for current operations, ownership, implemented
profiles and explicit limitations. New policies use public runtime services;
the compiler and delivery heap are shared with the legacy implementation.

The V2 numerical director uses public sample-view and trial services in
`tempo/numerical.h`. Runtime code owns private effects and complete participant
snapshots; policy code owns its iteration guesses and execution permutation.
[The numerical profile](numerical.md) documents the implemented smooth-interval
methods and adaptive step doubling. The [hybrid director](hybrid.md) shares
those trial services and adds exact boundary discovery, restoration and ordered
discrete reactions. Adapter boundary discovery is distinct from numerical
reevaluation and from consuming an event.

The periodic director uses the same event queue and semantic record service.
The runtime owns lazy activation registration and copied/frozen sampled views;
the native adapter owns its atomic activation and optional exact-event reaction.
The [periodic profile](periodic.md) specifies sampling before an instant's
reactions and separate event handling between ticks.

The sampled [composite adapter](composition.md) owns a child runtime with its
own local director. It delegates execution through public ceilings, sample
binding and state-scope services. Registry ownership forms a separate tree;
child plans are retained rather than flattened into the parent. Exact event/hybrid boundary mapping uses retained child runtimes and ingress ledgers. Broker topology is configured separately from this director tree.

## Native adapter hosts

V2 adapters call the public emission/timer services through an opaque context
host. A local runtime host assigns event identity, applies modeled connections,
and stages effects for publication. The native worker host captures the same
adapter operations with owned payloads; the authority later registers those
operations through its runtime. Placement adds no modeled reaction or delay.
The worker executes an issued grant and reports observed progress; it does not
run an independent grant algorithm. Acknowledgement gates the next callback
until the preceding effects have been registered or handed to ordered transport.

The current worker profile is limited to exact-event/conservative leaf callbacks.
A preconfigured native socket session now executes those callbacks in a worker
process. The public process bridge binds remote leaves into the ordinary runtime,
which remains the sole safe-grant authority. Native integration tests compare
one broker and a root/two-child hierarchy with two simulator workers. See
[transport protocol and worker contracts](../transport/README.md)
for the implemented pieces and their tests, including which process tests are
protocol fixtures rather than full simulator runs.

## Provisional event history

The [LP history service](speculation.md) shares the ordinary native event reactor
and checkpoint machinery. A public policy can execute a private event, inspect
owned emitted effects, restore an LP suffix and publish records below a proven
frontier. Receipt/cancellation knowledge belongs outside snapshots. The native
[Time Warp policy](timewarp.md) now uses this service for automatic local LP
dispatch, queued cancellation, held-message GVT and commitment. The
[distributed profile](distributed_timewarp.md) executes LP callbacks and restores
in native workers, with all-worker acknowledged commitment. [Model results](results.md) now distinguish
provisional assertions/FINISHED from immediate callback failures.
