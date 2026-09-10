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

**Value exchange with the firmware's physical environment.** The demo couples
*time*, and passes the guest's own measurements through tempo's ports. Getting
values into and out of the guest itself needs FastDyn's `world` plugin, which
was not compiled into the `libfastdyn.so` used here — the run logs
`Callback 'world_digital_out' not found in registry`. With that plugin built,
the natural next step is to replace the RLC FMU with a tempo participant and
let tempo own the coupling instead of FastDyn's advance-on-access path.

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
| `demo.py` | The federation, and a report of what the scheduler did |
| `fake_slave.py` | The budget protocol without QEMU, for running and testing without FastDyn |
| `../../tests/test_fastdyn_slave.py` | Adapter tests against the fake server |
| `../../python/tempo/external.py` | `ExternalParticipant`, the Python participant base |
