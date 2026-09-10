# Benchmarks

An elegant scheduler that significantly slows the simulators it coordinates is
not acceptable, so overhead is measured continuously rather than at the end.
The benchmark binary is built by default.

```console
$ ninja -C build
$ ./build/benchmarks/bench_scheduler
$ ./build/benchmarks/bench_scheduler 200 1000    # end_time in ms, quantum in ns
```

## What is measured

A **null participant** does nothing but move its own clock, so the numbers are
the scheduler's own cost with the simulator's cost removed. Scenarios climb
from bare scheduling to full tracing, so each row isolates one thing:

| Scenario | Isolates |
| --- | --- |
| bare scheduler, no ports (1, 8, 64 participants) | window and `advance_to` overhead, and how it scales |
| connected, values unchanged | change detection: routing that has nothing to do |
| connected, value every window | the routing path: harvest, queue, deliver |
| connected, selective trace | observability with a compiled filter |
| connected, full trace | observability with everything subscribed |

Representative output on one development machine (gcc 9.5, `debugoptimized`,
1 ns quantum, 200 ms of logical time — 200,000 windows):

```
scenario                                  per window   advances/s
bare scheduler, no ports (1 parts)           22.7 ns    44.0 M/s
bare scheduler, no ports (8 parts)          110.2 ns    72.6 M/s
bare scheduler, no ports (64 parts)         813.4 ns    78.7 M/s
connected, values unchanged (8 parts)       106.5 ns    75.1 M/s
connected, value every window (8 parts)     387.1 ns    20.7 M/s
connected, selective trace (8 parts)        848.9 ns     9.4 M/s
connected, full trace (8 parts)             863.7 ns     9.3 M/s
```

Two changes since the first table, both paid for deliberately:

- **Untraced paths cost 3-7% more** than they did, from per-participant
  horizons: `compute_next_inputs()` is an extra pass over the delivery queue
  and the participant list once per window. It bought correctness -- a
  participant that cannot stop precisely was previously starved by a delivery
  destined for someone else.
- **Traced paths cost 11-17% more**, from enforcing a subscription's value
  match at emit time. Before, `arg_mask`/`arg_value` were compiled into the
  plan and never consulted, so an address filter was silently ignored and
  every matching *type* was recorded. That was a correctness bug, not a
  saving.

One duplicate check is inherent to that design and is left in place. Callers
gate on the cheap `tempo_trace_wants()` so the no-observer path stays a single
branch; `tempo_trace_emit()` is then authoritative and re-checks the masks
before consulting the subscription list. The duplication only happens for
events that are actually recorded, which is the configuration that is expensive
anyway.

Also worth knowing when reading these: **the first run after a rebuild is not a
measurement.** A cold run of the 1-participant scenario read 45.7 ns/win,
double the warm figure, on an idle machine. Warm up once and take the second
number.

Read these as ratios, not absolutes. What matters:

- **Around 13 ns per `advance_to`** once there are several participants. That
  is the floor the scheduler adds per participant per window.
- **Change detection is nearly free.** "values unchanged" costs no more than
  "no ports": a write that does not change a value costs nothing downstream.
- **Routing is the largest remaining cost** when values do change — about
  37 ns per delivered value, across harvest, queue, and delivery. It is also
  the next thing worth optimising, and the shared-memory transport is where
  that goes.
- **Trace-disabled overhead is a branch.** The gap between the untraced and
  traced rows is the cost of actually recording, not the cost of the
  possibility of recording.

## The goal

The target is relative, not an arbitrary absolute throughput: a firmware
simulator running under the scheduler, with no meaningful cross-participant
synchronization, should lose less than about 5%. Inactive scheduler
functionality must be very cheap.

That number cannot be checked until the FastDyn adapter exists (phase 6). The
comparison to make then is:

```
FastDyn standalone
FastDyn under the scheduler, no cross-participant events
FastDyn under the scheduler, periodic synchronization
FastDyn under the scheduler, selective tracing
FastDyn under the scheduler, full tracing
```

## Known costs, in the order worth attacking

1. **Delivery queue.** A binary heap with a 40-byte entry per value in flight.
   It was 288 bytes before the payload moved into an arena, which cost 2.8× on
   the routing path — worth remembering as evidence that entry size dominates
   here.
2. **Per-participant loops at every window.** `compute_horizon` scans all
   participants for predictions, and `clear_changed` scans all of them at each
   communication point. Both are `O(participants)` per window and could be
   driven by a dirty list instead.
3. **`O(n²)` setup.** The dependency graph and component condensation use dense
   matrices. This is setup-time only and fine at tens to hundreds of
   participants, but it is the wrong shape for thousands.

## Method

- Build `debugoptimized` or `release`; a `debug` build is not a measurement.
- Change one thing at a time and keep the previous table.
- Prefer a longer run over repeating short ones; 200,000+ windows is stable.
- When a change makes something faster, check whether it also made a test
  weaker.
