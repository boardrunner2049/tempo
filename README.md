# tempo

A co-simulation scheduler: it coordinates independently executing systems
under one shared notion of simulated time — firmware under QEMU/FastDyn,
physical models, FMI components, network simulators, or anything else whose
execution can be advanced.

```
                   Scheduler
                       |
        +--------------+--------------+
        |              |              |
        v              v              v
    Firmware A     Firmware B       World
```

One firmware instance drives a motor; another reads a sensor influenced by
that motor through a shared physical model. tempo makes their interactions
respect logical time, and makes the resulting causal chain observable.

It is built around three requirements that are hard to add later, so none of
them are treated as optional:

- **Fast.** The common case is cheap. Configuration is compiled into an
  execution plan, so routing a value is index arithmetic rather than a lookup;
  participants read and write plain memory; nothing synchronizes merely
  because time passed.
- **Observable.** Logical time, participant identity, communication, and
  synchronization are exposed through one native event stream. Recording an
  event and stopping a participant are deliberately different things.
- **Convenient to drive.** Experiments are written in Python or TOML. The
  runtime stays native, and Python never enters the scheduler's loop.

Status: **phases 1 and 2 are implemented** — the core scheduler and the
federation compiler, tested against synthetic participants. One real simulator
is driven end to end: [`examples/fastdyn/`](examples/fastdyn/) schedules a
FastDyn/QEMU guest as a co-simulation slave over its QMP virtual-time budget,
and in the last of those demos **two firmware instances interact through one
physical model that tempo owns** — one actuating, one observing, with the
causal chain recoverable from the trace. That is the configuration the design
document opens with. A [native FMI 3 scalar adapter](adapters/fmi/README.md) now runs hybrid and
numerical profiles with optional state restoration. See
[`docs/roadmap.md`](docs/roadmap.md) for what is and is not there.

The versioned native
exact-event runtime now preserves repeated occurrences, enforces causal
microsteps, and exposes a public policy lifecycle and owned local checkpoints.
Run `build/examples/native_events` after building. See
[the current API contract](docs/runtime_api.md) and
[the milestone inventory](docs/runtime_inventory.md) for implemented evidence
and capability limits. Native numerical, adaptive, periodic, hybrid, composite,
conservative process and local/distributed event Time Warp profiles now have executable tests.
Distributed Time Warp uses a serialized authority and acknowledged commitment;
see [its execution and failure contract](docs/distributed_timewarp.md).
The [V2 configuration profile](docs/runtime_configuration.md) provides runnable
Python/TOML examples. The [support matrix](docs/support_matrix.md),
[T01–T35 acceptance map](docs/acceptance.md), and [measurements](docs/benchmarks.md)
describe the delivered profiles. Run `.venv/bin/python scripts/acceptance.py`
for a clean native/Python acceptance build. Real FMI and
[FastDyn-owned native integration](integrations/fastdyn/README.md) have documented
capability limits and measured reached-time evidence.

## Build

Needs a C11 compiler, Meson, Ninja, and Python 3.11+.

```console
$ python3 -m venv .venv && . .venv/bin/activate
$ pip install meson ninja cffi pytest
$ meson setup build --buildtype=debugoptimized
$ ninja -C build
$ meson test -C build            # C tests and Python tests
$ pip install -e .               # the control plane
$ pip install -e '.[plot]'       # optional: figures for the examples
```

## A first federation

```python
from tempo import Mock, Simulation

sim = Simulation(end_time="10ms", quantum="1ms", trace=True)

flight = sim.add(Mock("flight",
                      script="3ms:emit_sync 0 0.70",
                      outputs={"motor_command": "float64"}))
world = sim.add(Mock("world", echo=True, gain=3.2,
                     inputs={"motor_command": "float64"},
                     outputs={"angular_velocity": "float64"}))

sim.connect(flight["motor_command"], world["motor_command"], delay="500us")

with sim:
    sim.run()
    print(sim.value("world.angular_velocity"))   # 2.24
    print(sim.stats)
```

Or as a file:

```console
$ tempo-run examples/two_firmware.toml --stats
$ tempo-run examples/two_firmware.toml --explain     # what the compiler produced
$ tempo-run examples/two_firmware.toml --trace run.trace
$ ./build/tools/tempo-trace/tempo-trace dump run.trace
```

Driving a real emulator — tempo owns the clock, a FastDyn/QEMU guest executes
only what it is granted, and a firmware drives a real RLC circuit under that
same clock:

```console
$ python examples/fastdyn/demo.py --fake     # no FastDyn needed
$ python examples/fastdyn/demo.py            # against a real slave
$ python examples/fastdyn/rlc_demo.py        # real firmware + real physics
$ python examples/fastdyn/rlc_pair_demo.py --plot   # two guests, one clock
$ python examples/fastdyn/rlc_tempo_demo.py --plot  # tempo owns the physics too
$ python examples/fastdyn/rlc_shared_demo.py --plot # two firmwares, one circuit
```

![Two firmwares through one tempo-owned circuit](examples/fastdyn/rlc_shared_example.png)

![Two RLC guests on one tempo clock](examples/fastdyn/rlc_pair_example.png)

More in [`examples/`](examples/).

## The ideas worth knowing

**`advance_to(T)` means "run without passing T", not "run to T".** A
participant that stops at 3.17 ms because it sent a message another
participant will consume has done the right thing. Early return is the normal
case, and it is what lets firmware execute millions of instructions without
returning to the scheduler.

**Conservative grants account for queued and future effects.** Each incoming
connection limits destination progress using its producer's justified output
bound plus modeled physical delay. Grants are recomputed after each advance.
An unknown producer cannot authorize downstream progress beyond its reached
time plus that delay. Opaque zero-lookahead cycles report a progress error;
known autonomous activity contracts permit coordinated legacy mock cycles.

**Same-time events are ordered by `(time, microstep)`, not by faking time.**
No inventing `T + 1ns` to force an ordering. Physical time does not advance
during microsteps, and a zero-delay cycle that never settles is reported
rather than hung on.

**Observing is not synchronizing.** An observable event is a ring-buffer
write; a synchronizing event returns control to the scheduler. That
distinction is what allows millions of recorded events without millions of
stops.

**Configuration is compiled, not interpreted.** `from = "controller.motor"`
becomes a pair of slot indices before the run starts. Every configuration
mistake — a missing port, a type mismatch, two writers into one input — is
reported with the line that caused it, during setup.

**Runs are reproducible down to the event stream.** Ordering comes from stable
ids and sequence numbers, never from host thread scheduling or hash iteration
order. `reset()` puts the federation back and the next run's trace is
byte-identical.

## Documentation

| | |
| --- | --- |
| [`docs/architecture.md`](docs/architecture.md) | the two planes, module map, abstraction boundaries |
| [`docs/scheduling.md`](docs/scheduling.md) | the conservative policy, delays, microsteps, determinism |
| [`docs/observability.md`](docs/observability.md) | events, subscriptions, trace format |
| [`docs/adapters.md`](docs/adapters.md) | writing a participant for a real simulator |
| [`docs/configuration.md`](docs/configuration.md) | the Python and TOML surfaces |
| [`docs/benchmarks.md`](docs/benchmarks.md) | how overhead is measured, and what the numbers mean |
| [`docs/roadmap.md`](docs/roadmap.md) | phases, known gaps, non-goals |

## Layout

```
include/tempo/   public C API
src/             scheduler, federation compiler, routing, trace
adapters/        mock; optional native FMI 3 scalar profile
transport/       out-of-process participants (phase 4)
python/tempo/    control plane: bindings, Simulation, TOML, trace reader
tools/           tempo-trace (native), tempo-run (Python entry point)
tests/           C and Python tests
benchmarks/      scheduler overhead
examples/        runnable federations
```

The scheduler core does not know what QEMU is, and it never will: that
knowledge belongs in an adapter. Dependencies run `FastDyn -> tempo`, never
the reverse.

## License

MIT.
