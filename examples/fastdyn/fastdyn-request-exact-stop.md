# Request: an option to stop the guest exactly on its budget deadline

*A feature request for the FastDyn co-simulation budget interface, with
measurements. Reproduce them with `budget_probe.py` in this directory.*

> **Resolved.** Implemented as `[Machine] exact_budget_stop`, off by default.
> See [`fastdyn-response-exact-stop.md`](fastdyn-response-exact-stop.md), and
> the verification in this directory's README. Everything below is kept as the
> record of the problem and how it was diagnosed; the numbers it reports are
> the *default-mode* numbers, which still apply when the option is off.

---

## The ask

When a co-simulation master grants virtual time with `run-for(N)`, the guest
currently halts at the first translation-block boundary **at or after** its
deadline — typically ~150 µs late. We would like an **opt-in mode in which the
guest halts at exactly `total_budget`**, so that `currenttime == totalbudget`
after every slice.

Something like:

```toml
[Machine]
# Halt exactly on the budget deadline instead of at the first block boundary
# after it. Costs a check in the execution loop; buys exact exchange instants.
exact_budget_stop = true
```

Default off, so nothing existing changes.

---

## What is already exact — and this is the good news

The budget accounting is sound. Measured over 40 consecutive slices, with
`query-budget` read after each `STOP`:

- **`totalbudget` is the exact sum of everything granted.** Six 2 ms grants
  read back as exactly 2 000 000 / 4 000 000 / 6 000 000 / 8 000 000 /
  10 000 000 / 12 000 000 ns. No drift, no rounding.
- **Overshoot does not accumulate.** A slice that ran long is absorbed; it
  never compounds across a run.
- **Guest execution is deterministic** given a grant sequence, as documented.

That also tells us something useful about where the imprecision *is not*.
`budget_exhausted()` contains

```c
/* qemu/plugins/api.c */
if (ts >= bc->total_budget) {
    ...
    bc->total_budget = ts;      /* snap the budget forward to the time reached */
}
```

If the virtual-clock timer fired *late*, this snap would push `total_budget`
past the sum of the grants, and we would see it. We never do — `totalbudget`
stays exactly on the grant sums. **So the deadline is detected exactly; icount
is doing its job and stopping the vCPU at the right instruction.**

The imprecision is entirely in *delivering the stop*.

---

## What is not exact

`budget_exhausted()` requests the pause asynchronously:

```c
/* qemu/plugins/api.c — budget_exhausted() */
qemu_system_vmstop_request(RUN_STATE_PAUSED);
```

`qemu_system_vmstop_request()` sets a flag and wakes the main loop; the VM is
actually stopped later, when `main_loop_should_exit()` observes the request.
Between the virtual-clock timer firing at the deadline and that pause taking
effect, the vCPU is still runnable and keeps retiring instructions — and in
icount mode every retired instruction advances virtual time. So the guest ends
up past its deadline by however many instructions it got through in that gap.

The relevant code, for reference (line numbers will drift):

| Where | What |
| --- | --- |
| `qemu/qom/qom-qmp-cmds.c` — `init_budget_system()` | `timer_init_ns(&bc_tcb.budget_timer, QEMU_CLOCK_VIRTUAL, budget_exhausted, &bc_tcb)` |
| `qemu/qom/qom-qmp-cmds.c` — `qmp_run_for()` | `total_budget += budget`, then calls the callback directly to resume |
| `qemu/plugins/api.c` — `budget_exhausted()` | arms the timer at `total_budget`, or requests the async vmstop when the deadline has passed |

This matches the note already in `docs/CoSimulationSlave.md` — that fixing the
jitter "would mean stopping on an icount deadline inside the TCG execution loop
rather than on an asynchronous vmstop request". This request is asking for
exactly that, as an option.

---

## Measurements

All on one machine, `icount = { shift = 5, sleep = false, align = false }`,
`stop_on_start = true`, the `world_rlc_gpio` firmware.

**Distribution over 40 consecutive 500 µs slices:**

```
min 0  ·  median 139 µs  ·  mean 117 µs  ·  p90 158 µs  ·  max 289 µs
4 of 40 slices stopped exactly on the deadline
```

**Insensitive to host conditions** (worst overshoot, 2–2.5 ms slices):

| Condition | Worst overshoot |
| --- | --- |
| One guest, idle host | 192 µs |
| One guest, host saturated with 8 busy loops | 129 µs |
| Two guests, both being granted time | 196 µs |

Saturating the host made it slightly *smaller*, and a second QEMU instance did
not move it. That is consistent with the diagnosis above: the gap is bounded by
icount's own execution granularity, not by wall-clock scheduling.

**It is a fixed cost per stop, not a percentage.** 500 µs slices and 2 ms
slices both overshoot by about the same ~150 µs. At `shift = 5` that is roughly
4 700 instructions — about "one more execution round". So the *relative* error
is set entirely by the slice size:

| Slice | Median overshoot as a fraction |
| --- | --- |
| 20 ms | 0.7% |
| 5 ms | 2.8% |
| 500 µs | **28%** |

**One outlier we cannot explain.** A single observation of **1 300 896 ns**
overshoot — 4.5× the maximum of the 40-sample run — on the *first slice after
`stop_on_start`*, with two guests running. It has never reproduced. Cold-start
effects (first-time block translation of the whole startup path, FMU load, page
faults) are a guess; we have not established the cause. We mention it because
it is the reason a guard band has to be sized for a tail rather than a median.

---

## Why it matters to us

We are driving FastDyn as a participant in a co-simulation scheduler that owns
logical time. A conservative scheduler must guarantee that no participant runs
past a time at which one of its inputs changes, so a guest that overshoots its
granted horizon has, in principle, computed with data it should not have seen.

We handle this today with a **guard band**: we ask for `deadline - guard` so
the actual stop lands inside `[deadline - guard, deadline]`, and we abort the
run if the guest passes the guard. That is safe — the imprecision becomes
*stopping early*, which a conservative scheduler handles natively — but it
costs three things:

1. **A floor on the communication quantum.** A ~150 µs fixed cost per stop
   means a sub-millisecond quantum is mostly overshoot. We cannot go below
   about 5 ms and keep the error under a few percent.
2. **No same-time coupling.** A zero-delay (algebraic) connection needs the
   producer to stop *at* the producing instant and the consumer to re-evaluate
   there. A guard band structurally cannot do that, so a FastDyn participant
   cannot take part in an algebraic loop with another model. Every connection
   to it must carry a delay.
3. **Non-reproducible exchange instants.** Guest execution is deterministic;
   where it stops is not. Two runs of the same grant sequence agree on what the
   firmware computed but not on where the master was allowed to observe it.

None of these are correctness problems for us today. They are resolution
limits, and they are the limits that would matter for tightly coupled work —
for instance two firmware instances meeting in one shared physical model at
sub-millisecond rates.

---

## What would satisfy the request

With the option enabled, after every `run-for(N)`:

```
query-budget  ->  currenttime == totalbudget
```

exactly, for any slice size, including very small ones. Equivalently: the
overshoot distribution collapses to all zeros.

`budget_probe.py` in this directory checks precisely that and prints the
distribution, so it can serve as the acceptance test:

```bash
python examples/fastdyn/budget_probe.py --slice 500us --slices 40 --verbose
```

We would also expect the existing behaviour to be unchanged with the option
off, which the same probe verifies by producing today's numbers.

---

## Notes on compatibility

- **Nothing on our side needs to change to benefit.** Our adapter's
  `advance_to(T)` contract already permits stopping exactly on target; the
  guard band would simply be configured to zero. So this can land whenever it
  is convenient, without coordination.
- **The snap-forward stays correct either way.** `bc->total_budget = ts` becomes
  a no-op when the stop is exact, which it already effectively is.
- **A master that reconciles against `currenttime`** — as
  `docs/CoSimulationSlave.md` instructs, and as we do — keeps working
  unchanged in both modes.
- If the exact stop turns out to cost measurable throughput in the TCG loop,
  that is a good argument for it being an option rather than the default, which
  is why we are asking for it as one.

---

## Reproducing all of the above

```bash
# in the tempo checkout, venv active, FASTDYN_ROOT pointing at FastDyn
python examples/fastdyn/budget_probe.py --slice 500us --slices 40 --verbose
python examples/fastdyn/budget_probe.py --slice 2ms --slices 20
python examples/fastdyn/budget_probe.py --slice 2ms --slices 20 --load
```

The probe uses FastDyn's own `utils/fastdyn_cosim.py` `BudgetMaster`, so
nothing about our scheduler is in the measurement path. It needs
`build-world/libfastdyn.so` because the config it borrows drives the RLC world
model; any `stop_on_start` config with `icount` would do.
