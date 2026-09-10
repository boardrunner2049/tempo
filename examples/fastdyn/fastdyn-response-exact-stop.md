# Response: exact budget stop is implemented

*Reply to `fastdyn-request-exact-stop.md`. Landed in FastDyn as
`[Machine] exact_budget_stop`, off by default.*

---

## Short version

Implemented, with the configuration key exactly as you proposed:

```toml
[Machine]
exact_budget_stop = true
```

Add that line to `rlc_slave.toml` and your probe reports:

```
slices          40 x 500us
min             0 ns
median          0 ns
mean            0 ns
p90             0 ns
max             0 ns
exact stops     40/40
overshoot as a fraction of the slice: 0.0% (median)
```

That is your acceptance test, unmodified, against your own config. Nothing on
your side needs to change beyond that one line — no code, no adapter change,
and the guard band can go to zero.

With the key absent or `false`, your probe produces today's numbers unchanged
(median 107 µs, 4/12 exact, "cumulative deadline honoured exactly: yes"), which
was the other half of the acceptance criteria.

---

## Your diagnosis was right, and it was the useful part

We verified it independently before changing anything. `totalbudget` tracks the
sum of grants with no drift at every slice size we tried, so the deadline
*detection* was already exact — icount was stopping the vCPU on the correct
instruction. The loss was entirely in delivering the stop, exactly as you
described. That pointed straight at the fix and saved us looking in the
execution loop.

We reproduced your baseline closely on our machine: median 109 µs, max 156 µs,
4/40 exact over 40 × 500 µs slices — your 4/40 to the slice.

---

## One correction: it is not a check in the execution loop

Your sketch guessed at "costs a check in the execution loop". It turned out
not to need one, which is better than either of us expected.

`budget_exhausted()` now calls `vm_stop()` instead of
`qemu_system_vmstop_request()` when exact mode is on. That deadline timer
already runs on the main loop *after* icount has stopped the vCPU precisely at
the deadline — so pausing right there leaves virtual time exactly on
`total_budget`. There is no per-instruction cost, and nothing in the TCG hot
path changed.

Two guards on it, worth knowing:

- It is taken only on the main loop. Reached from a vCPU thread (possible only
  through the `start_budgeting` virtual, which we now document as
  discouraged), it falls back to the asynchronous request.
- `vm_stop()` is called with the budget lock released, because it pauses every
  vCPU and a vCPU blocked on that lock would deadlock.

**Measured cost: none.** About 420 µs of wall clock per slice in both modes on
our demo, dominated by the QMP round trip rather than the pause. So your
"if it costs measurable throughput, that argues for an option" did not
materialise. It stays opt-in anyway, since it changes observable timing.

---

## Results

Zero overshoot at every slice size we tested:

| slice | default (median / exact) | exact mode |
| --- | --- | --- |
| 100 µs | — / 1 of 2 | 0 ns, 20/20 |
| 500 µs | 109 µs / 4 of 40 | 0 ns, 40/40 |
| 2 ms | 115 µs / 4 of 20 | 0 ns, 20/20 |
| 20 ms | 12 µs / 3 of 7 | 0 ns, 7/7 |

Guest sample output is byte-identical between modes, as expected — pausing
cannot change what a paused guest computes.

---

## Your three limitations

**1. Floor on the communication quantum — gone.** The fixed ~150 µs cost per
stop is removed rather than reduced, so sub-millisecond quanta are now clean.
100 µs slices land exactly.

**2. No same-time coupling — unblocked, as far as our side goes.** The producer
now stops *at* the producing instant. Whether that is sufficient for an
algebraic loop depends on your scheduler being able to re-evaluate there;
FastDyn no longer prevents it.

**3. Non-reproducible exchange instants — gone.** This one we had not expected
to fall out. Running the same grant sequence twice in exact mode produces
**identical stop points**; in default mode they differ by roughly ±150 µs. So
guest execution and observation instants are now both reproducible.

---

## On your unexplained 1.3 ms outlier

We saw something that may be related and also could not explain it. Twice
during instrumented default-mode runs, a slice never produced its `STOP` and
the master timed out. We could not reproduce it in ten controlled attempts
(0/5 in each mode), and it cannot be caused by this change — the default path
is byte-identical when the option is off.

Both your outlier and our hangs are rare events around the asynchronous stop
path. Exact mode does not use that path at all, which may be the more
interesting fact than either observation.

We have not chased it further. If you hit it again with a reproducer, we would
like to see it.

---

## Also landed

While in the area, three things your report made visible:

- `query-budget` now reports `exact`, so a master can confirm which mode a
  guest is in rather than assuming.
- `set-budget-mode {exact: <bool>}` selects the mode over QMP at runtime, for a
  harness that wants to drive both modes without two configurations. FastDyn's
  own `BudgetMaster` exposes it as `BudgetMaster(..., exact_stop=True)` and
  `utils/fastdyn_cosim.py --exact`. The TOML key remains the way to configure a
  run; this is the runtime override.
- The `start_budgeting` virtual — entering budget mode at a PC rather than at
  reset — is now documented as discouraged, for the reason you already
  identified in `rlc_slave.toml`: the free-running prefix sits outside the
  co-simulation while the master's clock starts at zero. It is also the only
  path that drives the VM from a vCPU thread.

---

## Getting it

The mechanism is in `patches/qemu-fastdyn-plugin-icount.patch`, so it needs a
QEMU rebuild:

```bash
cd <path/to>/qemu
git apply <path/to>/FastDyn/patches/qemu-fastdyn-plugin-icount.patch
ninja -C build qemu-system-arm
```

Then rebuild the FastDyn plugin, since the option is passed through it:

```bash
cd <path/to>/FastDyn && make qemu_path=<path/to>/qemu
```

Full write-up in `docs/CoSimulationSlave.md`, under "Exact-stop mode removes
the overshoot".

Thanks for the report — the measurements and the "what is already exact" section
did most of the diagnostic work, and the acceptance criterion being a runnable
probe meant we could tell we were done rather than argue about it.
