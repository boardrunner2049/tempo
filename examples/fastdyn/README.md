For the runtime assignment's native execution path, use the
[FastDyn-owned adapter and delivery patches](../../integrations/fastdyn/README.md).
The Python budget-loop examples below are preserved historical demonstrations.

# FastDyn under tempo's clock

FastDyn can hand its clock to an external process: the patched QEMU exposes a
virtual-time budget over QMP, so a master grants the guest a slice of virtual
time and the guest executes exactly that far and pauses itself. That is
tempo's participant contract, so these demos make a real FastDyn/QEMU guest
one participant in a tempo federation — scheduled alongside others, on one
logical clock.

```
        tempo scheduler  (owns logical time)
              |
              +-- firmware : FastDyn/QEMU, granted virtual time over QMP
              +-- ...      : other participants, same clock
```

---

## Quick start

Every command is run from the tempo checkout with the venv active.

| I want to… | Run |
| --- | --- |
| See it work, with nothing installed | `python examples/fastdyn/demo.py --fake` |
| Drive one real guest | `python examples/fastdyn/demo.py` *(needs a slave you started)* |
| **Real firmware driving real physics** | `python examples/fastdyn/rlc_demo.py --exact --plot` |
| **Two guests on one clock** | `python examples/fastdyn/rlc_pair_demo.py --exact --quantum 1ms --end 10ms --plot` |
| **tempo owning the physics too** | `python examples/fastdyn/rlc_tempo_demo.py --plot` |
| **Two firmwares through one circuit** | `python examples/fastdyn/rlc_shared_demo.py --plot` |
| The same, in FastDyn's default budget mode | `python examples/fastdyn/rlc_pair_demo.py --plot` |
| Measure the budget interface itself | `python examples/fastdyn/budget_probe.py --slice 500us --slices 40 --exact` |
| Replot a finished run | `python examples/fastdyn/rlc_plot.py rlc_pair_run` |
| See every option | any of them with `--help` |

The RLC demos and the probe start their own FastDyn slaves, so they are one
command each. `demo.py` is the exception: it attaches to a slave you start
yourself, and tells you how if it cannot find one.

**Use `--exact` if your FastDyn has it.** It needs `exact_budget_stop`, which
requires the QEMU patch and plugin rebuilt — see
[Exact-stop mode](#exact-stop-mode-prefer-it-if-your-fastdyn-has-it). Without
it the demos still work, in default mode, with a guard band. `--exact` fails
with a message rather than silently falling back.

### Choosing `--quantum` and `--end`

These matter more than anything else you can pass, and the right values differ
by mode.

| | Default mode | With `--exact` |
| --- | --- | --- |
| Quantum floor | The guard band is subtracted from every window, so the quantum must comfortably exceed it. 6 ms against a 2 ms guard. | None. 1 ms works; 100 µs slices land exactly. |
| Guard | `--guard 2ms` for two guests, `1ms` for one. Sized for the tail, not the median. | Zero, automatically. |
| End of run | The last `guard` is not executable, so the guest stops short of `--end`. | Reaches `--end` exactly. |

**`--end` is what costs wall time.** The demo firmware busy-waits and `icount`
charges virtual time per instruction, so a virtual millisecond costs seconds of
host time — and tempo advances participants one after another, so two guests
cost roughly twice one. Rough budget on this machine:

| Configuration | Virtual time | Wall time |
| --- | --- | --- |
| `rlc_demo.py --end 12ms` | 12 ms, 1 guest | 2–3 min |
| `rlc_pair_demo.py --exact --end 10ms` | 10 ms, 2 guests | 4–6 min |
| `demo.py --fake` | 20 ms, no QEMU | under a second |

Iterate with `demo.py --fake`, which exercises the same adapter and guard-band
logic against a fake budget server, and only reach for a real guest when you
need real physics.

### What to look for in the output

For the two-guest run, three things answer "are they on the same time axis?":

```
window     tempo now        guest a        guest b       skew
     0           1ms        1000000        1000000          0     <- skew
     ...
  worst skew between guests: 0 ns                                 <- summary
          time         V(a)         V(b)    difference
        960764     0.1005 V     0.1005 V    0.00e+00 V            <- physics
```

and the demo closes with an explicit "what this run does and does not
establish" section, because zero skew in `--exact` is a guarantee while zero
skew in default mode is only an observation.

### Setup

```bash
# from the tempo checkout, with the venv active
pip install -e '.[plot]'        # matplotlib, only needed for --plot
```

Two things must be true on the FastDyn side:

1. **`build-world/libfastdyn.so` must exist.** The world plugin is
   self-enabling at build time — `virtuals/world/meson.build` compiles itself
   in if a built `tools/world` is present and prints `skipping` otherwise.
   FastDyn's default `build/libfastdyn.so` was built without it, which is why
   [`rlc_slave.toml`](rlc_slave.toml) points at `build-world/` instead.
2. **`FASTDYN_ROOT`** must point at the FastDyn checkout. It defaults to
   `../fastdyn`, a sibling of the tempo checkout.

**For `rlc_tempo_demo.py` only**, build its firmware once. That demo uses no
world plugin, so it does not need `build-world`; it needs an ARM
cross-compiler:

```bash
PATH=/data/arm-gnu-toolchain-13.3.rel1-x86_64-arm-none-eabi/bin:$PATH \
    examples/fastdyn/firmware/rlc_mailbox/build.sh
```

That writes `examples/fastdyn/binaries/rlc_mailbox.elf`. Running the demo
without it fails with the build command in the message.

If the world plugin is missing, the failure is at *run* time, not
configuration time:

```
Error: Callback 'world_digital_out' not found in registry
```

and the firmware then reads `0xDEADBEEF` for every ADC sample — which looks
like a physics bug rather than a build one. The RLC demos check for that
string and say so explicitly.

### Expect minutes, not seconds

The demo firmware busy-waits between samples and `icount` charges virtual time
per instruction, so **a virtual millisecond costs seconds of host time**. The
defaults are modest for that reason. `--fake` runs the same federation in
milliseconds against a fake budget server, and is the right way to iterate on
anything tempo-side.

---

## The demos

### `demo.py` — the minimal arrangement

tempo grants virtual time; the guest executes it; the guest's own telemetry
(`guest_time`, `overshoot`) crosses tempo's compiled ports to a second
participant. No physics. Runs against a fake budget server with `--fake`, so
it needs no FastDyn at all — which is what the test suite uses.

### `rlc_demo.py` — real firmware, real physics

FastDyn's own RLC demo with tempo holding the clock. The firmware toggles a
GPIO pin that drives the circuit's supply, then reads the capacitor back as
millivolts. The circuit is an FMI 3 model; the pins are firmware functions
bound to world virtuals.

The world plugin advances physics **on access** — each pin callback brings the
circuit up to the guest's current virtual time before acting. Since tempo owns
guest time, tempo transitively owns the physics clock: the circuit can never
run ahead of what tempo granted. Three clocks have to agree, and they do.

```
window    tempo now         guest   overshoot  firmware samples (pin, capacitor)
     0    4800928ns       4800928      300928  -
     1    9367264ns       9367264      300928  #0 pin=1 1106 mV
     2    9800928ns      13867264      300928  #1 pin=1 2019 mV
     4   14367264ns      18800928      300928  #2 pin=1 2555 mV
     6   19300928ns      19647648      300928  #3 pin=1 2866 mV
```

The world plugin also records its own trace at 100 µs, far finer than the
firmware's sampling:

```
  198 rows, 0 ns to 19221024 ns
       4700832     1.082 V    0.2443 A
       9400960     1.990 V    0.1476 A
      14107648     2.529 V    0.0869 A
         final     2.867 V    0.0488 A
```

Two checks worth making in that output. The physics' final voltage,
**2.867 V**, matches the firmware's last sample, **2866 mV** — the firmware
really is reading the model, not a constant. And the clocks are ordered as
they must be: the circuit's last instant (19,221,024 ns) ≤ the guest's virtual
time (19,647,648 ns) ≤ tempo's logical time (20 ms).

`--end 45ms` runs long enough to see the pin go low and the capacitor
discharge, at maybe five minutes.

### `rlc_pair_demo.py` — two guests, one clock

Two independent FastDyn instances, each with its own copy of the same RLC
model, both granted virtual time by one tempo scheduler. It answers: if tempo
synchronizes them, do they land on the same time axis?

```
window     tempo now        guest a        guest b       skew   samples
     0           4ms        4000000        4000000          0   -
     1           8ms        8000000        8000000          0   a#0=1106mV  b#0=1106mV
     2          10ms       10000000       10000000          0   a#1=2019mV  b#1=2019mV

  worst skew between guests: 0 ns (guard band 2000000 ns)

          time         V(a)         V(b)    difference
        960764     0.1005 V     0.1005 V    0.00e+00 V
       4803824     1.1061 V     1.1061 V    0.00e+00 V
       9607648     2.0198 V     2.0198 V    0.00e+00 V

  worst difference on the common axis: 0.000e+00 V
```

Yes — same axis, same samples, physics identical to zero. But separating what
that *proves* from what it *observed* is where the limits live:

| | |
| --- | --- |
| **Guaranteed by construction** | tempo picks one horizon per window and logical time is the minimum over live participants. Neither guest can pass the horizon, and skew between them is bounded by the guard band. Holds regardless of the host. |
| **Guaranteed by determinism** | `icount` makes guest execution a function of the time granted, and the model is deterministic. Same granted time → same voltage. The physics is a function of virtual time, not wall time. |
| **Observed, not guaranteed** | Zero skew. Both guests happened to stop exactly on their deadlines; they need not. Each halts at a translation-block boundary at or *after* its deadline, so they can stop at different instants — a later run at a 4 ms quantum measured 116 µs of skew. What is bounded is the guard band, not the skew within it. |
| **Out of scope** | The two circuits are independent. Nothing couples them. |

### `rlc_tempo_demo.py` — tempo owns the physics

In the demos above, the circuit is an FMU *inside* FastDyn, advanced by the
`world` plugin whenever the firmware touches a pin. tempo owns the clock, and
therefore the physics clock transitively — but FastDyn owns the coupling.

This one moves the model. There is **no world plugin at all**.

```
        tempo scheduler
             |
             +-- firmware : FastDyn/QEMU, granted virtual time over QMP
             |      pin  --------------->  supply
             |      sensor <-------------  voltage
             +-- rlc      : a series RLC integrated by tempo
```

```console
$ python examples/fastdyn/rlc_tempo_demo.py --plot
```

Useful options beyond the shared ones: `--quantum` is also the coupling delay
in each direction, so it is the knob that trades resolution against how stale
a value the firmware reads; `--compare DIR` names a FastDyn-owned run to
measure against (default `rlc_run`, skipped if absent); `--no-exact` falls back
to FastDyn's default budget mode and a guard band.

#### The channel: a mailbox in shared SRAM

The other demos' pins are naked stubs whose entry addresses FastDyn binds to
world virtuals, so their values live in registers — unreachable from outside
QEMU. This demo uses different firmware
([`firmware/rlc_mailbox/`](firmware/rlc_mailbox/)) that writes the pin level
and reads the sensor value from a struct at guest `0x20040000`. The RAM region
is `backend = "file"` with `share = true`, so QEMU maps it `MAP_SHARED` and
this process maps the same file and sees the guest's writes directly.

**No locking is involved**, and that is a property of slave mode rather than
luck: the guest only runs when tempo has granted it virtual time, and tempo
only touches the mailbox once it has stopped. The two never execute at the same
moment.

Build the firmware once:

```bash
PATH=/data/arm-gnu-toolchain-13.3.rel1-x86_64-arm-none-eabi/bin:$PATH \
    examples/fastdyn/firmware/rlc_mailbox/build.sh
```

#### The loop is closed

```
window    tempo now     pin   capacitor        guest   firmware samples
     0        100us    3.30    0.0000 V       100000   -
    28       2900us    3.30    0.5553 V      2900000   #0 pin=1 500 mV
    57       5800us    3.30    1.2923 V      5800000   #1 pin=1 1247 mV
    86       8700us    3.30    1.8499 V      8700000   #2 pin=1 1817 mV
   115      11600us    3.30    2.2540 V     11600000   #3 pin=1 2230 mV

  firmware: 120 slices, guard 0 ns (exact stops), 0 window(s) too narrow
  firmware: mailbox live, pin=1, last sensor write 2289 mV, 117 writes
  rlc: 1200 integration steps to 12000000 ns, vc=2.3001 V, i=0.1127 A
```

Every link is doing something: the firmware drove the pin, tempo's model
integrated it, tempo wrote the capacitor voltage back into guest memory, and
the firmware read it. "mailbox live" means the firmware stamped its magic word,
which confirms both that it booted and that its linker script and the adapter
agree on the address.

#### What changes by moving the model

**The coupling becomes explicit and delayed.** Each hop is a compiled tempo
connection with a delay, so the firmware reads a capacitor voltage a window or
two old; FastDyn's advance-on-access is implicitly instantaneous instead. The
demo measures the difference against a recorded FastDyn-owned run:

```
        time    tempo-owned   FastDyn-owned    difference
     4803824       1.0572 V        1.1061 V        4.89e-02 V
     9607648       1.9897 V        2.0198 V        3.02e-02 V
```

The tempo-owned curve sits *below*, because its model sees the supply one delay
late and is shifted right. The residual scales linearly with the delay, which
is what identifies it as the delay rather than a model disagreement:

| coupling delay | offset at 9.6 ms |
| --- | --- |
| 400 µs | 121 mV |
| 200 µs | 59 mV |
| 100 µs | 29 mV |
| 50 µs | 15 mV |
| 25 µs | 7 mV |
| 0 (extrapolated) | 2.0189 V, against the FMU's 2.0198 V |

So the two models agree to about 1 mV once the delay is removed, and
`--quantum` controls it. They were also compared directly: RK4 against 100 rows
of a recorded `rlc_trace.csv` agrees to 2.3 × 10⁻⁴ V — the difference being
that `RlcModel` substeps at 10 µs while the bundled FMU takes one step per
100 µs call.

**The physics becomes schedulable.** The circuit is a participant with its own
logical time, capabilities and trace. It advertises `RESET` and
`SAME_TIME_ITER` — the latter honestly, since neither output depends
instantaneously on the supply, so a zero-delay connection into it settles in
one microstep. And a *second* firmware could be connected to the same circuit,
which the private-FMU arrangement structurally cannot do.

**The model is Python**, which for an in-process participant is normally the
wrong answer. It is defensible here because it is advanced once per window in a
federation whose other participant costs seconds of wall time per virtual
millisecond. A model that mattered for throughput belongs in C.

---

### `rlc_shared_demo.py` — two firmwares, one circuit

The configuration the design document opens with:

```
    Firmware A writes an actuator command  ->  the model changes
        ->  the sensor value changes  ->  Firmware B observes it
```

Two independent FastDyn guests, one RLC circuit, and tempo owning the clock,
the model and the coupling:

```
        tempo scheduler
             |
             +-- firmware_a : drives the pin  ------>  rlc.supply
             +-- rlc        : one series RLC, integrated by tempo
             +-- firmware_b : reads the capacitor <--  rlc.voltage
```

```console
$ python examples/fastdyn/rlc_shared_demo.py --plot
```

![Two firmwares through one tempo-owned circuit](rlc_shared_example.png)

#### Why this is interaction, not just a shared clock

`firmware_b`'s own pin is left **unconnected**. B physically cannot drive the
circuit, so every change B reads was caused by A through the physics. The demo
states that and shows the readings:

```
did B observe A?
  firmware_b's pin is unconnected, so B cannot drive the circuit.
  firmware_b read: [418, 1154, 1766, 2181]
```

[`rlc_pair_demo.py`](rlc_pair_demo.py) could not do this: there each FastDyn
owns a private FMU, so two guests share a clock but have no shared *state* to
meet in. Moving the model into tempo removed that obstacle.

#### One command's journey, recovered from the trace

```
       200us  firmware_a   wrote     pin = 3.3000 V
       400us  rlc          received  firmware_a.pin -> rlc.supply
       600us  rlc          wrote     voltage = 0.0062 V
       800us  firmware_b   received  rlc.voltage -> firmware_b.sensor
```

Four records, three participants, one logical timeline. Nothing printed this
while it happened: each record carries a logical time, a stable participant id
and a global sequence number, so the chain is reconstructable afterwards. The
connection ids are resolved from the compiled plan by port path rather than
assumed from the order they were added, so rewiring cannot silently produce a
wrong chain.

The 200 µs gaps are the connection delays. Because the coupling is explicit,
the latency from actuation to observation is a property of the compiled plan
rather than an accident of scheduling — the difference from advance-on-access,
where it is whatever the firmware's access pattern happened to make it.

#### What it costs

tempo advances participants one after another within a window, so two guests
plus a model cost roughly twice the wall time of one guest. `--end 18ms` runs
long enough for A's pin to go low and for B to watch the capacitor discharge.

---

---

## The plot

![Two RLC guests on one tempo clock](rlc_pair_example.png)

That figure is a real run, committed as a reference so you can see the result
without waiting for QEMU. Reproduce it with `rlc_pair_demo.py --plot`.

`--plot` renders the run, and `--save DIR` (on by default) keeps the data so a
run can be replotted without re-executing QEMU — which matters when a run
costs minutes.

```bash
python examples/fastdyn/rlc_pair_demo.py --plot     # writes rlc_pair_run/rlc.png
python examples/fastdyn/rlc_plot.py rlc_pair_run    # replot later
python examples/fastdyn/rlc_plot.py rlc_pair_run -o /tmp/figure.png
```

The figure has two panels sharing one x axis, which is **logical time**:

- **capacitor voltage** — one line per guest, with the firmware's own samples
  as open circles. A handful of observations against a continuous transient,
  which is the point of recording the physics separately.
- **current** — the circuit's other state variable.

Vertical rules mark tempo's communication windows: the instants at which the
scheduler took control and every participant had to agree on the time. The
subtitle carries the quantum, the guard band, the worst skew, and the worst
voltage difference, so a figure is self-describing.

Three details in that figure are worth reading deliberately.

**The two guests are one curve.** Guest *a* is drawn solid and guest *b*
dashed on top, so the dashes reveal the line beneath. If they diverged you
would see two curves; the fact that you see one dashed line is the result.

**The firmware's samples sit on the physics.** Open circles and squares are
what the firmware actually read — a handful of observations against a
continuous transient. Their exact instants are not reported, only the window
they were printed in, so the plotter recovers each one by searching the world
trace *within that window* for the matching voltage. That is why they land on
the curve rather than beside it.

**The physics curve stops before logical time does.** The world plugin
advances the circuit *on access* — a pin callback brings it up to the guest's
current virtual time. After the firmware's last ADC read it is busy-waiting
and touches nothing, so the circuit is simply not advanced. The dotted rule
marks that instant. This is a real property of the arrangement, not a
truncated file: the physics is only ever as current as the last thing that
looked at it.

A saved run directory holds:

| File | |
| --- | --- |
| `run.json` | what was configured, and the headline numbers |
| `windows.csv` | one row per communication window: tempo's time, each guest's time, the skew |
| `samples.csv` | what the firmware itself observed |
| `world_<name>.csv` | the physics, as the world plugin recorded it |

---

## How the adapter works

```
tempo:    advance_to(T)
FastDyn:  run-for(T - now)  ->  wait for STOP  ->  query-budget
```

The adapter speaks QMP over a socket and links nothing, so the dependency
direction (`FastDyn -> tempo`, never the reverse) is not at issue. It reuses
FastDyn's own `BudgetMaster` rather than reimplementing the protocol.

### The guard band

FastDyn cannot stop on a nanosecond: the guest halts at a translation-block
boundary at or *after* its deadline. tempo rejects *any* overshoot, because a
participant that runs past its target may have computed with inputs that were
about to change. Both positions are correct and incompatible as stated.

The resolution is a **guard band**: the adapter asks for `target - guard`, so
the guest's actual stop lands inside `[target - guard, target]` and never past
the horizon tempo granted. The guard lives in the adapter, not the scheduler,
because it is a property of how QEMU stops — and the scheduler is not allowed
to know what QEMU is (Rule 1). An overshoot beyond the guard is reported, not
absorbed.

Two consequences:

- **The quantum must comfortably exceed the guard.** The guard is subtracted
  from every window, so a quantum near the guard leaves no room to progress.
- **The last `guard` of a run is not executable.** A 20 ms federation with a
  500 µs guard leaves the guest at ~19.6 ms. That is honest, not a rounding
  error.

### Exact-stop mode: prefer it if your FastDyn has it

Everything in this section about guard bands describes FastDyn's **default**
budget mode, in which the guest halts at the first translation-block boundary
at or after its deadline. FastDyn now also has an opt-in mode that halts
precisely on the deadline:

```toml
[Machine]
exact_budget_stop = true
```

It was added in response to
[`fastdyn-request-exact-stop.md`](fastdyn-request-exact-stop.md); the reply is
[`fastdyn-response-exact-stop.md`](fastdyn-response-exact-stop.md). Pass
`--exact` to any demo here to use it, and to `budget_probe.py` to measure it.

Verified independently in this tree, with the probe unmodified:

```
slices          40 x 500us  (exact_budget_stop)
min 0 · median 0 · mean 0 · p90 0 · max 0
exact stops     40/40
```

and at 100 µs slices — a size that was 28% overshoot before — 25 of 25 exact.

**What it changes for this adapter.** `FastDynSlave(..., exact=True)` sets the
mode over QMP and defaults the guard band to **zero**. Then `advance_to`
reaches its target exactly, so there are no early returns, no window "too
narrow to grant", and no unexecutable tail at the end of a run:

```
window     tempo now        guest a        guest b       skew
     0           1ms        1000000        1000000          0
     ...
     9          10ms       10000000       10000000          0

  rlc_a: 10 slices, guard 0 ns (exact stops), 0 window(s) too narrow to grant
  rlc_b: 10 slices, guard 0 ns (exact stops), 0 window(s) too narrow to grant
  worst skew between guests: 0 ns
```

That run used a **1 ms quantum**, which was not previously possible: the guard
band alone had to be 2 ms.

**And it upgrades the answer to the two-guest question.** With exact stops both
guests land on the horizon *exactly*, so the skew is zero **by construction**
rather than by luck — as long as both are live and granted the same horizon.
The "observed, not guaranteed" caveat above applies to default mode only.

It stays opt-in here rather than becoming the default, because it needs a
FastDyn whose QEMU patch and plugin carry the option; without it, `--exact`
fails with a message saying so rather than silently falling back.

### How big is the overshoot, and what drives it?

Measured on this machine, all with 2–2.5 ms slices:

| Condition | Worst overshoot |
| --- | --- |
| One guest, idle host | 192 µs |
| One guest, host saturated (8 busy loops) | 129 µs |
| Two guests, both being granted time | 196 µs |

And the distribution over 40 consecutive 500 µs slices:

```
min 0  ·  median 139 µs  ·  mean 117 µs  ·  p90 158 µs  ·  p99 187 µs  ·  max 289 µs
4 of 40 slices stopped exactly on the deadline
```

So it sits in a 0–300 µs band with a tight body, and **neither host CPU load
nor a second guest moved it**.

The number that matters is that this is a **fixed cost per stop, not a
percentage**: 500 µs slices and 2 ms slices overshoot by the same ~150 µs. So
the relative error is set by the quantum — 0.75% at a 20 ms quantum, 30% at a
500 µs one. Fine-grained coupling is where this becomes unusable, and the
budget interface is the reason, not tempo. That is consistent with what the overshoot actually is: virtual
time is derived from instructions retired, so the overshoot is the number of
instructions the guest retires between its deadline timer firing and the stop
landing at a translation-block boundary. 200 µs at `icount shift=5` is about
6,000 instructions — roughly "finish the current block and drain the request".
It is a virtual-time quantity, not a wall-clock one.

An earlier version of this file claimed contention inflated the overshoot to
~800 µs. That was wrong: it generalised from a single observation without
testing it. What actually happened is recorded below, because the outlier is
real even though the explanation was not.

**The outlier.** The first two-guest attempt used the single-guest guard of
500 µs and aborted at once:

```
error: rlc_b: the guest reached 4800896 ns for a target of 4000000 ns,
overshooting the 500000 ns guard band by 800896 ns.
```

That is 1.3 ms past the deadline — six times anything measured since, and it
happened on the very first slice after `stop_on_start`. It has not reproduced.
Cold-start effects (first-time block translation across the whole startup path,
FMU load, page faults) are a plausible guess and nothing more; the cause is
not established.

**What to do about it.** Size the guard for the worst overshoot you actually
observe, with margin for a rare outlier, and treat the first slice after
resume as the place one is most likely to appear. The demos default to a guard
well above the measured band for that reason — `rlc_pair_demo.py` uses 2 ms
against a 6 ms quantum. What makes this safe rather than a guess is that the
adapter *reports* a breach instead of absorbing it: an overshoot past the guard
aborts the run, because a guest that ran past the horizon tempo granted has
computed with inputs it should not have seen. A guard that turns out to be too
small is a loud failure, not a quiet wrong answer.

Every nanosecond of guard is logical time the guests cannot be asked to
execute, so this trades directly against resolution.

### What the budget does and does not guarantee

Worth stating plainly, because "the budget does not honour timing" would be
the wrong conclusion from the numbers above.

**Honoured exactly.** `totalbudget` is the exact sum of everything granted —
measured as 2M, 4M, 6M, 8M, 10M, 12M ns across six 2 ms grants, with no drift.
The guest never runs *less* than it was granted, overshoot does not
accumulate, and guest execution is a deterministic function of the grant
sequence. Cumulative virtual time is trustworthy.

**Not honoured.** The instant of any individual stop. The guest halts at the
first translation-block boundary at or after its deadline, ~150 µs late
typically.

That distinction is why tempo survives it. A conservative scheduler needs
"this participant did not run past a time at which its inputs changed" — not
"this participant stopped exactly at T". The guard band converts imprecision
into *stopping early*, which is a first-class outcome (`EARLY_RETURN`), and a
breach of the guard aborts the run rather than being absorbed. Correctness is
preserved; resolution is spent.

What it does rule out:

| | Default mode | With `exact_budget_stop` |
| --- | --- | --- |
| **Fine quanta** | A ~150 µs fixed cost per stop makes a sub-millisecond quantum mostly overshoot. | Gone. 100 µs slices land exactly. |
| **Repeatable exchange instants** | Guest *execution* is deterministic; where it stops is not. | Gone. The same grant sequence produces identical stop points. |
| **Unattended long runs** | The tail is real — one 1.3 ms outlier outside a 40-sample run that peaked at 289 µs — so a guard sized to the median will abort eventually. | No guard to size. |
| **Zero-delay coupling** | A guard band cannot stop *at* a producing instant, so a FastDyn participant cannot sit in an algebraic loop. | Unblocked on FastDyn's side, still blocked on ours — see below. |

The zero-delay row deserves its own sentence, because it is the one thing the
new mode does *not* finish. A same-time connection needs the producer to stop
at the instant it produces a value, and tempo can only ask FastDyn to stop at
an instant it already knows about. Learning that instant means FastDyn
reporting a *synchronizing event* — the scheduler-trap half of the design,
which does not exist yet. So: exact stops are necessary for same-time coupling
and not sufficient, and the remaining work is on our side plus the trap
mechanism.

**The fix, if any of that becomes binding**, is the one FastDyn's own
documentation names: stop on an icount deadline *inside* the TCG execution
loop rather than on an asynchronous vmstop request. That would make the stop
exact, let the guard band go to zero, and open up both fine quanta and
same-time coupling. It is a change to
`patches/qemu-fastdyn-plugin-icount.patch`, not to tempo or to this adapter —
and nothing here would need to change to take advantage of it, because
`advance_to` already permits stopping exactly on target.

[`fastdyn-request-exact-stop.md`](fastdyn-request-exact-stop.md) writes that
up as a request to the FastDyn developers, with the measurements, the code
path, and an acceptance test. [`budget_probe.py`](budget_probe.py) reproduces
every number in it, using FastDyn's own `BudgetMaster` so that nothing about
tempo is in the measurement path:

```console
$ python examples/fastdyn/budget_probe.py --slice 500us --slices 40 --verbose
```

The diagnosis it lands on is worth stating here too, because it is not what
the jitter looks like at first: **the deadline is detected exactly, and only
the stop is delivered late.** `budget_exhausted()` snaps `total_budget`
forward to the time actually reached, so a late-firing timer would show up as
`totalbudget` drifting past the sum of the grants — and it never does. The
overshoot is entirely the instructions the guest retires between the
virtual-clock timer firing and `qemu_system_vmstop_request()` taking effect.

### Why this participant does not advertise RESET

FastDyn's budget only moves forward — no rewind, and a slice cannot be
replayed. So `FastDynSlave` declares `EARLY_RETURN` and nothing else, and
tempo refuses `reset()` before the run rather than letting a federation
silently desynchronize.

### Why the adapter is Python

tempo participants are normally native, because Python in the scheduler's loop
would defeat the point. An out-of-process participant is the exception: every
`advance_to` here is a QMP command and a blocking wait for an event, so the
cost is the round trip and Python's contribution is unmeasurable. Writing it
in Python reuses FastDyn's tested client instead of reimplementing QMP inside
the runtime. `tempo.ExternalParticipant` exists for exactly that case and says
so; for anything in-process, write C.

---

## What attaching a real simulator found

Worth more than any amount of reasoning about one. All fixed, with regression
tests.

### In tempo

**A crash.** An output port with no connection dereferenced a NULL routing
index: `build_routes` returned early when a federation had no connections, so
`out_route_off` was never allocated, and `harvest()` reads it for every output
slot. Any participant publishing a value nobody consumed segfaulted. Every
previous test happened to connect all of its outputs.

**A starvation bug.** `compute_horizon` clamped *every* participant to the
earliest pending delivery in the federation. Sound but pessimistic, and it
starved the guard-band participant: with the horizon pinned at a delivery
destined for someone else, the firmware was left with a window narrower than
its guard, forever. Horizons are now per participant, clamped only by
deliveries that participant actually receives.

**A declared-but-unused reason code.** `TEMPO_BLOCKED` was recorded in
`p->blocked` and never read. It now means two things: a blocked participant
with no input ports does not pin global logical time, and a window in which
every live participant is blocked with nothing in flight ends the run cleanly
instead of spinning until the stall detector calls it an error.

### In the adapter — the same trap twice

Both are the mistake FastDyn's documentation warns about: *reconcile against
the reported time, never against the sum of what you asked for.*

**A meaningless metric.** Overshoot measured against the master's own computed
deadline reads as *negative* when a long slice is absorbed by the next grant.
`--verbose` printed `overshoot -69600 ns`. Fixed by measuring
`reached - budget_ns`.

**A hang.** QEMU's `total_budget` is the sum of grants and lags the guest's
reported time by the last overshoot, so a grant computed as
`deadline - currenttime` under-shoots. Usually harmless — the shortfall does
not accumulate — but when a window is small the slice can be *smaller than the
overshoot*, the new deadline lands behind the guest, and the budget is
exhausted on arrival. The guest never emits another `STOP`: it sits paused at
0% CPU and the master waits forever. Observed with a final window granting
23,712 ns while the guest was 79,872 ns past its budget. Fixed by granting
`deadline - budget_ns`.

The regression test uses a stub master that raises on an exhausted grant rather
than hanging, so the failure mode is a test failure. My first attempt at that
test passed *with the bug reintroduced* — the shortfall does not drift, so a
long run does not trigger it; a small window does.

---

## Limits

**Coupling between guests works** — see
[`rlc_shared_demo.py`](rlc_shared_demo.py). What remains on that axis is scale
rather than mechanism: more than two guests, and something more interesting
than a two-state circuit between them.

**Wall time is the binding constraint.** tempo's scheduler is single-threaded:
within a window it advances participants one after another, in the compiled
execution order. That is exactly what makes the run deterministic, and it means
two guests cost roughly twice the wall time of one rather than running
concurrently. Overlapping them is the process transport's job (phase 4), and it
would have to preserve the ordering guarantee to be worth having.

**Tight coupling is out of reach.** Stop points jitter by roughly ±150 µs for
one guest and further under contention, so exchange instants are not repeatable
to better than the guard band. Guest execution is deterministic; the
composition is only as tight as its loosest participant. Fixing that would mean
stopping on an icount deadline inside the TCG loop rather than on an
asynchronous vmstop request.

---

## Files

| Path | Role |
| --- | --- |
| `fastdyn_slave.py` | The adapter: `advance_to` over the QMP budget protocol, with the guard band |
| `demo.py` | The minimal federation; `--fake` needs no FastDyn |
| `rlc_demo.py` | One guest, real firmware and real physics |
| `rlc_pair_demo.py` | Two guests on one clock, with skew and physics comparison |
| `rlc_plot.py` | Save and plot a run; also a standalone replotter |
| `rlc_tempo_demo.py` | tempo owning the clock, the model and the coupling |
| `rlc_shared_demo.py` | Two firmwares interacting through one tempo-owned circuit |
| `rlc_model.py` | A series RLC as a tempo participant, RK4 with internal substeps |
| `mailbox.py` | The shared-SRAM mailbox, mapped from the guest's RAM file |
| `fastdyn_mailbox.py` | `FastDynSlave` plus the mailbox data path |
| `firmware/rlc_mailbox/` | Firmware that exchanges through the mailbox, and its build script |
| `rlc_slave.toml` | Slave-mode RLC config, pointing at the world-enabled plugin |
| `rlc_tempo_slave.toml` | Slave-mode config with no world plugin, for the tempo-owned demo |
| `fake_slave.py` | The budget protocol without QEMU, for running and testing without FastDyn |
| `budget_probe.py` | Measures the budget interface's stop precision, via FastDyn's own client |
| `fastdyn-request-exact-stop.md` | The request to the FastDyn developers for an exact-stop option, with the evidence |
| `fastdyn-response-exact-stop.md` | Their reply: implemented as `[Machine] exact_budget_stop` |
| `../../tests/test_fastdyn_slave.py` | Adapter tests against the fake server |
| `../../python/tempo/external.py` | `ExternalParticipant`, the Python participant base |
