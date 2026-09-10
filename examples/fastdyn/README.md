# FastDyn as a tempo participant

FastDyn can hand its clock to an external process: the patched QEMU exposes a
virtual-time budget over QMP, so a master grants the guest a slice of virtual
time and the guest executes exactly that far and pauses itself. See
`docs/CoSimulationSlave.md` in the FastDyn tree.

That is tempo's participant contract, almost exactly:

```
tempo:    advance_to(T)
FastDyn:  run-for(T - now)  ->  wait for STOP  ->  query-budget
```

This directory drives a real FastDyn guest as one participant in a tempo
federation.

```
        tempo scheduler  (owns logical time)
              |
              +-- firmware : FastDyn/QEMU, granted virtual time over QMP
              |
              +-- monitor  : an ordinary tempo participant, same clock
```

There are two demos:

| | |
| --- | --- |
| [`demo.py`](demo.py) | The minimal arrangement: tempo grants virtual time, the guest executes it, and the guest's own telemetry crosses tempo's ports. Runs against a fake budget server with `--fake`, so it needs no FastDyn. |
| [`rlc_demo.py`](rlc_demo.py) | **The physics demo.** The firmware drives an RLC circuit through a GPIO pin and reads the capacitor back, with tempo owning the clock for all of it. Spawns the slave itself. |
| [`rlc_pair_demo.py`](rlc_pair_demo.py) | **Two guests, one clock.** Two independent FastDyn instances, each with its own RLC circuit, both scheduled by one tempo. Shows what "synchronized by tempo" does and does not buy. |

## What this adds over FastDyn's own master

`utils/fastdyn_cosim.py` already grants fixed slices in a loop, and this
adapter reuses it rather than reimplementing QMP. What tempo adds is that the
guest stops being *the* thing being driven and becomes one participant among
several: the scheduler picks the horizon, other participants advance to the
same instant, values cross compiled ports, and one trace records all of it in
logical-time order.

The firmware publishes two real measurements into the federation — the virtual
time it actually reached, and how far past its deadline the last slice ran —
so the monitor consumes genuine data from a real QEMU rather than something
invented for the demo.

## Run it

Against a real slave, in two terminals:

```console
# terminal 1, in the FastDyn tree
$ ./fastdyn-env/bin/fastdyn run -c configs/cosim_slave.toml -o fastdyn_work_cosim

# terminal 2, here
$ python examples/fastdyn/demo.py --verbose
```

With no FastDyn at all, against a fake budget server that reproduces the
documented protocol including measured overshoots:

```console
$ python examples/fastdyn/demo.py --fake
```

`FASTDYN_ROOT` points at the FastDyn checkout; it defaults to `../fastdyn`.

## Measured, against a real guest

20 ms of logical time, 5 ms quantum, 500 µs guard band:

```
  [firmware] granted   4500000 ns  reached    4616736 ns  overshoot  116736 ns
  [firmware] granted   4500000 ns  reached    9180640 ns  overshoot  180640 ns
  [firmware] granted   4500000 ns  reached   13500000 ns  overshoot       0 ns
  [firmware] granted    616736 ns  reached   14116736 ns  overshoot       0 ns
  [firmware] granted   4500000 ns  reached   18762656 ns  overshoot  145920 ns
  [firmware] granted    737344 ns  reached   19354080 ns  overshoot       0 ns
  [firmware] granted    145920 ns  reached   19628544 ns  overshoot  128544 ns

  logical time reached   20ms
  guest virtual time     19628544 ns
  monitor saw            14116736 ns
  federation finished    True

  firmware: 7 slices, 19500000 ns granted, guest reached 19628544 ns;
            overshoot max 180640 ns, mean 81691 ns, guard 500000 ns,
            2 window(s) too narrow to grant
```

A 100 ms run at a 20 ms quantum and 1 ms guard measured an overshoot peak of
**280,736 ns** — a little above the ~250 µs FastDyn's own documentation quotes.

**On wall time.** The demo firmware busy-waits between samples, and under
`icount` every instruction costs virtual time, so a virtual millisecond can
take seconds of host time: the 20 ms run above took a few minutes. The limit
in practice is the host, not the scheduler. The defaults here are modest for
that reason, and `--fake` runs the same federation in milliseconds.

## Measure overshoot against the guest, not against your own arithmetic

QEMU's `total_budget` is the sum of everything granted, and the guest stops at
the first translation-block boundary at or after it. So a slice that runs long
is absorbed by the next one, and cumulative virtual time tracks the grants
even though individual boundaries do not.

A master that measures overshoot against its *own* computed deadline
therefore sees the absorption as a **negative** overshoot, which is
meaningless. The first version of this adapter did exactly that, and
`--verbose` printed `overshoot -69600 ns`. FastDyn's documentation says it
plainly — reconcile against the reported time, never against the sum of what
you asked for — and it is worth taking literally. The adapter now measures
`reached - budget_ns`, which is always the real distance past the guest's own
deadline.

Note that this does not affect the guard band's soundness: because grants are
computed from the reported time, the cumulative budget never exceeds the
deadline the adapter aimed at, so `reached <= target` still holds whenever the
overshoot is within the guard.

## The RLC demo: three clocks, one authority

`rlc_demo.py` is FastDyn's own RLC physics demo with tempo holding the clock.
The firmware toggles a GPIO pin that drives the circuit's supply, then reads
the capacitor back as millivolts. The circuit is an FMI 3 model; the pins are
firmware functions bound to world virtuals.

What makes it interesting is that the world plugin advances physics **on
access** -- each pin callback brings the circuit up to the guest's current
virtual time before acting. Since tempo owns guest time, tempo transitively
owns the physics clock: the circuit can never run ahead of what tempo granted.
Three clocks have to agree, and they do.

```console
$ python examples/fastdyn/rlc_demo.py
```

It spawns the slave itself, because the guest's own output is part of the
result -- each firmware sample has to be attributed to the tempo window it
appeared in.

```
window    tempo now         guest   overshoot  firmware samples (pin, capacitor)
     0    4800928ns       4800928      300928  -
     1    9367264ns       9367264      300928  #0 pin=1 1106 mV
     2    9800928ns      13867264      300928  #1 pin=1 2019 mV
     3   14300928ns      14300928      300928  -
     4   14367264ns      18800928      300928  #2 pin=1 2555 mV
     5   18867264ns      19036960      300928  -
     6   19300928ns      19647648      300928  #3 pin=1 2866 mV
     7         20ms      19647648      300928  -

  tempo logical time     20ms
  guest virtual time     19647648 ns
  firmware: 7 slices, 19500000 ns granted, guest reached 19647648 ns;
            overshoot max 300928 ns, mean 97801 ns, guard 500000 ns
```

The capacitor charges only while a slice is running. Between windows the
firmware computes nothing and the circuit does not advance.

The world plugin also writes its own trace at 100 µs -- far finer than the
firmware's sampling, which is the point of recording it:

```
  198 rows, 0 ns to 19221024 ns
          time   capacitor     current
             0     0.000 V    0.0000 A
       4700832     1.082 V    0.2443 A
       9400960     1.990 V    0.1476 A
      14107648     2.529 V    0.0869 A
      18814336     2.846 V    0.0511 A
         final     2.867 V    0.0488 A
```

Two things worth checking in that output. The physics' final voltage,
**2.867 V**, matches the firmware's last sample, **2866 mV** -- the firmware
really is reading the model, not a constant. And the clocks are ordered as
they must be: the circuit's last instant (19,221,024 ns) is at or before the
guest's virtual time (19,647,648 ns), which is at or before tempo's logical
time (20 ms).

`--end 45ms` runs long enough to see the pin go low and the capacitor
discharge, at maybe five minutes of wall time.

### It needs the world-enabled plugin

The world plugin is self-enabling at build time: `virtuals/world/meson.build`
compiles itself in if a built `tools/world` is present, and prints `skipping`
otherwise. FastDyn's default `build/libfastdyn.so` was built without it, so
[`rlc_slave.toml`](rlc_slave.toml) points at `build-world/libfastdyn.so`
instead.

Getting this wrong does not fail at configuration time. It fails at run time
with

```
Error: Callback 'world_digital_out' not found in registry
```

and the firmware then reads `0xDEADBEEF` for every ADC sample, which looks
like a physics bug rather than a build one. `rlc_demo.py` checks the slave's
output for that string and says so explicitly.

## The interesting part: FastDyn cannot stop on a nanosecond

The guest halts at a translation-block boundary at or *after* its deadline, so
a slice runs slightly long. FastDyn documents this as under 250 µs on a 20 ms
slice; the run above measured **280,736 ns**, a little above that figure.

tempo rejects *any* overshoot, because a participant that runs past its target
may have computed with inputs that were about to change. Both positions are
correct, and they are incompatible as stated.

The resolution is a **guard band**: the adapter asks for `target - guard`, so
the guest's actual stop lands inside `[target - guard, target]` and never past
the horizon tempo granted. The guard lives in the adapter, not the scheduler,
because it is a property of how QEMU stops — and the scheduler is not allowed
to know what QEMU is (Rule 1). If the guest ever overshoots the guard too,
that is reported rather than absorbed; an assumption that has stopped holding
is worth an error.

Two consequences worth knowing:

- **The quantum must exceed the guard band**, comfortably. The guard is
  subtracted from every window, so a quantum near the guard leaves no room to
  make progress. 20 ms against 1 ms is fine; 1.5 ms against 1 ms is not.
- **The last `guard` of a run is not executable.** The guest above reached
  99.17 ms of a 100 ms federation. That is honest, not a rounding error.

## Why this participant does not advertise RESET

FastDyn's budget only moves forward: there is no rewind and a slice cannot be
replayed. So `FastDynSlave` declares `EARLY_RETURN` and nothing else, and
tempo refuses `reset()` before the run rather than letting a federation
silently desynchronize. A fuzzing loop that needs reset needs FMI state
serialization first, which is an open problem on the FastDyn side too.

## Three things this found in tempo

Attaching a real simulator is worth more than any amount of reasoning about
one. All three are fixed, with regression tests.

**A crash.** An output port with no connection dereferenced a NULL routing
index: `build_routes` returned early when a federation had no connections at
all, so `out_route_off` was never allocated, and `harvest()` read it for every
output slot. Any participant that published a value nobody consumed
segfaulted. Every previous test happened to connect all of its outputs.

**A starvation bug.** `compute_horizon` clamped *every* participant to the
earliest pending delivery in the federation. That is sound but pessimistic,
and it starved the guard-band participant: with the horizon pinned at a
delivery destined for the monitor, the firmware was left with a window
narrower than its guard, forever. Horizons are now per participant, clamped
only by deliveries that participant actually receives — strictly less
pessimistic, still sound, and a participant with no inputs is never clamped at
all.

**A declared-but-unused reason code.** `TEMPO_BLOCKED` was recorded in
`p->blocked` and never read. It now means two things: a blocked participant
with no input ports does not pin global logical time (nothing can ever reach
it, so holding the federation at its clock buys no correctness), and a window
in which every live participant is blocked with nothing in flight ends the run
cleanly instead of spinning until the stall detector calls it an error. A
participant that stops progressing *without* declaring BLOCKED still gets that
error, which is the diagnostic that matters for a genuinely wedged federation.

## Two guests on one clock

`rlc_pair_demo.py` runs two independent FastDyn instances, each with its own
copy of the same RLC model, both granted virtual time by one tempo scheduler.
It exists to answer a specific question: if tempo synchronizes them, do they
land on the same time axis?

```console
$ python examples/fastdyn/rlc_pair_demo.py
```

```
window     tempo now        guest a        guest b       skew   samples
     0           4ms        4000000        4000000          0   -
     1           8ms        8000000        8000000          0   a#0=1106mV  b#0=1106mV
     2          10ms       10000000       10000000          0   a#1=2019mV  b#1=2019mV

  rlc_a: 3 slices, 10000000 ns granted, guest reached 10000000 ns; overshoot max 0 ns
  rlc_b: 3 slices, 10000000 ns granted, guest reached 10000000 ns; overshoot max 0 ns
  worst skew between guests: 0 ns (guard band 2000000 ns)

  the two circuits, sampled on a common time axis
          time         V(a)         V(b)    difference
        960764     0.1005 V     0.1005 V    0.00e+00 V
       4803824     1.1061 V     1.1061 V    0.00e+00 V
       9607648     2.0198 V     2.0198 V    0.00e+00 V

  worst difference on the common axis: 0.000e+00 V
```

So: yes. Same axis, same samples, physics identical to zero.

But it is worth separating what that run *proves* from what it merely
*observed*, because the difference is where the arrangement's limits live.

**Guaranteed by construction.** tempo picks one horizon per window, and
logical time is the minimum over live participants. Neither guest can pass the
horizon, and the skew between them is bounded by the guard band. That holds
regardless of what the host is doing.

**Guaranteed by determinism.** `icount` makes guest execution a deterministic
function of the virtual time granted, and the RLC model is deterministic. So
the same granted time gives the same capacitor voltage in both -- the physics
is a function of virtual time, not of wall time.

**Observed, not guaranteed: zero skew.** Both guests happened to stop exactly
on their deadlines here. They need not. Each halts at a translation-block
boundary at or after its deadline, and the pause is requested from a
virtual-clock timer and serviced by that QEMU's main loop -- so a busy host
moves the stop point. When the stop points differ, the two guests sit at
different virtual times at the same tempo window, and each world advances on
access to *its own* guest's time, so the traces are sampled at different
instants. The curves still agree as functions of virtual time; they are just
recorded at different points along it.

### Overshoot is not a property of the guest

The first attempt at this demo used the single-guest guard band of 500 µs and
failed immediately:

```
error: rlc_b: the guest reached 4800896 ns for a target of 4000000 ns,
overshooting the 500000 ns guard band by 800896 ns.
```

Two QEMU instances contend for host CPU, the main loop services the vmstop
request later, and the overshoot grew from roughly 300 µs alone to about
800 µs with a second instance running. The adapter refused the run rather than
let a guest execute past the horizon tempo had granted, which is the behaviour
worth having: a silently absorbed overshoot is a causality violation that
shows up later as inexplicable physics.

The practical rule: **the guard band must be sized for the worst overshoot
under the contention you actually run**, and the quantum must comfortably
exceed the guard. `rlc_pair_demo.py` defaults to a 2 ms guard against a 6 ms
quantum for that reason. More guests will need more guard, and every
nanosecond of guard is logical time the guests cannot be asked to execute.

### These two circuits do not interact

Each FastDyn owns its own FMU, so this demonstrates *synchronization*, not
*coupling*. Two firmwares influencing each other through one shared physical
model is the next step, and it needs tempo to own the physics rather than each
FastDyn owning a private copy -- otherwise there is no shared state for them
to meet in.

### Wall time doubles

tempo's scheduler is single-threaded: within a window it advances participants
one after another, in the compiled execution order. That is exactly what makes
the run deterministic, and it means two guests cost roughly twice the wall
time of one rather than running concurrently. Overlapping them is the process
transport's job (phase 4), and it would have to preserve the ordering
guarantee to be worth having.

## Grant against the budget, not against your own clock

This one cost a real hang, and it is the same trap as the overshoot metric
above -- which is the reason it is worth writing down twice.

QEMU's `total_budget` is the sum of everything granted. The guest's reported
`currenttime` is where it actually stopped, which is *ahead* of the budget by
the last overshoot. So a grant computed as `deadline - currenttime`
under-shoots by that overshoot.

Usually that is harmless: the shortfall stays at one overshoot rather than
accumulating, because the guest advances by exactly what it was granted. But
when a window is small -- the last window of a run, or one clamped by a
pending delivery -- the slice can be *smaller than the overshoot*. The new
deadline then lands behind the guest, the budget is exhausted the moment it is
granted, and the guest never emits another `STOP`. QEMU sits at 0% CPU,
paused, and the master waits forever.

That is exactly what happened here: the final window granted 23,712 ns while
the guest was 79,872 ns past its budget.

The fix is one line -- grant `deadline - budget_ns` -- plus the check that the
result is positive. `tests/test_fastdyn_slave.py` pins it with a stub master
that raises on an exhausted grant instead of hanging, so the failure mode is a
test failure rather than a hung suite. A guard band close to the quantum is
what makes the slices small enough for this to bite, so that is the
configuration the test uses.

## Why the adapter is Python

tempo participants are normally native, because Python in the scheduler's loop
would defeat the point. An out-of-process participant is the exception: every
`advance_to` here is a QMP command and a blocking wait for a `STOP` event, so
the cost is the round trip and Python's contribution to it is unmeasurable.
Writing it in Python reuses FastDyn's own tested client instead of
reimplementing QMP and JSON inside the runtime.

`tempo.ExternalParticipant` exists for exactly that case and says so. For
anything in-process, write C — see `docs/adapters.md`.

## What is not here

**tempo owning the physics itself.** In the RLC demo the circuit is FastDyn's
FMU, advanced by the world plugin on access. tempo owns it only transitively,
through guest time. The stronger arrangement replaces the FMU with a tempo
participant, so tempo schedules the firmware and the circuit as two
participants and owns the coupling directly -- which is also what would let a
second firmware instance share the same physical model.

**Multiple FastDyn instances.** The reason slave mode is interesting for
swarm work: grant every worker the same slice, wait for all their `STOP`
events, exchange at the boundary. tempo already schedules N participants
deterministically, so this is mostly a matter of adding a second
`FastDynSlave` — but it has not been tried, and QEMU instances contend for
host CPU in ways that need measuring.

**Tight coupling.** FastDyn's stop points jitter by roughly ±150 µs between
runs because the pause is serviced by QEMU's main loop. Guest *execution* is
deterministic, so this is safe — a paused guest computes nothing — but it
means exchange instants are not repeatable to better than the guard band.
tempo's own determinism is exact; the composition is only as tight as its
loosest participant.

## Files

| Path | Role |
| --- | --- |
| `fastdyn_slave.py` | The adapter: `advance_to` over the QMP budget protocol, with the guard band |
| `demo.py` | The minimal federation, and a report of what the scheduler did |
| `rlc_demo.py` | The physics demo: spawns the slave, attributes firmware samples to tempo windows, reads the world trace |
| `rlc_pair_demo.py` | Two guests on one clock, with a skew and physics comparison |
| `rlc_slave.toml` | Slave-mode RLC config, pointing at the world-enabled plugin |
| `fake_slave.py` | The budget protocol without QEMU, for running and testing without FastDyn |
| `../../tests/test_fastdyn_slave.py` | Adapter tests against the fake server |
| `../../python/tempo/external.py` | `ExternalParticipant`, the Python participant base |
