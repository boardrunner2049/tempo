# Runtime performance and fidelity measurements

These measurements describe the implemented profiles, not a before/after
speedup. Five measured repetitions follow one warmup for every case. Raw runs,
configuration hashes, library/input hashes and machine/build metadata are in
[`benchmarks/results/runtime-delivery`](../benchmarks/results/runtime-delivery/)
and [`benchmarks/results/fastdyn-coordination`](../benchmarks/results/fastdyn-coordination/).
Tempo revision `e00cdf0`, GCC 9.5.0, C11 `debugoptimized` (`-O2`, no sanitizer),
Python 3.12.3, Linux x86_64, Intel Xeon w5-3435X, 32 logical CPUs. These runs
were sequential with respect to this task's benchmarks/tests; the shared host
was not CPU-pinned or isolated from other users. Short timings are noisy.

Python constructs configurations outside the timed interval, then invokes one
native run. Setup times are separately retained. Process run time includes
orderly native shutdown and child reaping; local cleanup is excluded. Logical
time never comes from these wall clocks. Every run validates completion and
fidelity; repeats must have the same normalized committed trace hash.

## Reproduce

```sh
.venv/bin/meson compile -C build
TEMPO_LIB="$PWD/build/libtempo.so" .venv/bin/python benchmarks/run_runtime.py \
  --output /tmp/tempo-measurements-new \
  --fmi-reference /absolute/Reference-FMUs-build/temp/Dahlquist

# Use the FastDyn environment, patched binary and rendered guest configuration
# described in integrations/fastdyn/README.md. Output directories must be new.
TEMPO_LIB="$PWD/build/libtempo.so" /absolute/fastdyn-venv/bin/python \
  benchmarks/run_fastdyn.py --fastdyn /absolute/FastDyn \
  --guest-config /absolute/rendered-guest.toml \
  --probe /absolute/fastdyn-build/adapters/tempo/fastdyn_tempo_probe \
  --output /tmp/fastdyn-measurements-new
```

Both scripts record one warmup as repetition `-1`, excluded from summaries.
The runtime script also retains the original seven scheduler scenarios with
200 ms simulated time and **1000 ns** quantum (200,000 windows). Earlier prose
incorrectly described that combination as a 1 ns quantum; the old unarchived
throughput estimates are not comparable evidence for this implementation.

## Runtime results

Times below are microseconds for the entire configured run, median [min, max].
The numerical rows simulate one second; their suffix is the communication step
in nanoseconds. Error is the maximum absolute endpoint error against
`A=cosh(1)+2*sinh(1)`, `B=sinh(1)+2*cosh(1)`, separately from iteration residuals.
All four numerical method sequences reduce endpoint error as the step shrinks.
Iterative convergence solves the coupling equations; it does not make that
coarse discrete trajectory exact. Adaptive tolerances are local step-doubling
indicators, not bounds on global error.

| Workload | Median µs [min, max] | Endpoint error |
|---|---:|---:|
| `jacobi-single-100000000ns` | 8.571 [8.025, 12.140] | 0.19640955 |
| `jacobi-single-50000000ns` | 13.961 [13.631, 18.550] | 0.10217294 |
| `jacobi-single-25000000ns` | 24.905 [24.831, 25.055] | 0.052150486 |
| `jacobi-single-12500000ns` | 48.292 [47.335, 48.821] | 0.02635098 |
| `jacobi-iterative-100000000ns` | 40.906 [40.360, 41.226] | 0.23336717 |
| `jacobi-iterative-50000000ns` | 61.396 [60.294, 100.238] | 0.111347 |
| `jacobi-iterative-25000000ns` | 124.949 [106.668, 140.138] | 0.054439954 |
| `jacobi-iterative-12500000ns` | 190.193 [187.450, 207.495] | 0.026923095 |
| `gauss_seidel-single-100000000ns` | 8.575 [8.144, 13.984] | 0.11422382 |
| `gauss_seidel-single-50000000ns` | 13.979 [13.683, 14.075] | 0.057961212 |
| `gauss_seidel-single-25000000ns` | 46.579 [26.056, 52.545] | 0.029183547 |
| `gauss_seidel-single-12500000ns` | 53.636 [48.586, 108.810] | 0.014641303 |
| `gauss_seidel-iterative-100000000ns` | 27.918 [26.521, 38.613] | 0.23336717 |
| `gauss_seidel-iterative-50000000ns` | 44.992 [43.813, 55.523] | 0.111347 |
| `gauss_seidel-iterative-25000000ns` | 82.825 [74.120, 84.284] | 0.054439954 |
| `gauss_seidel-iterative-12500000ns` | 267.993 [131.388, 292.399] | 0.026923095 |
| `adaptive-jacobi-0.001` | 177.985 [171.385, 184.263] | 0.032342826 |
| `adaptive-jacobi-0.0001` | 318.626 [301.824, 613.094] | 0.0082951494 |
| `events-registered_events-trace-0` | 1102.104 [1069.810, 1167.048] | 0 |
| `events-registered_events-trace-1` | 1138.914 [1079.112, 1643.946] | 0 |
| `events-conservative-trace-0` | 3849.497 [3723.291, 3901.314] | 0 |
| `events-conservative-trace-1` | 3755.565 [3624.229, 4860.745] | 0 |
| `events-optimistic-trace-0` | 259065.524 [255148.726, 264663.155] | 0 |
| `events-optimistic-trace-1` | 257324.677 [254884.171, 293809.412] | 0 |
| `rollback-cascade` | 20.401 [19.210, 24.799] | 0 |
| `process-root` | 444039.988 [441845.724, 447869.019] | 0 |
| `process-hierarchy` | 659332.876 [652169.992, 662443.408] | 0 |
| `multiple-rates` | 133.712 [130.849, 152.560] | 0 |
| `hybrid-flat` | 50.734 [49.933, 55.907] | 4.4408921e-16 |
| `hybrid-nested` | 66.663 [63.377, 75.563] | 4.4408921e-16 |
| `reference-fmu-100000000ns` | 15.545 [14.484, 16.167] | 0.019201001 |

The 1,000-input event cases all commit the same 2,000 reactions and end at
A=1000/B=500500. Their committed hashes agree across registered-event,
conservative, optimistic and trace on/off configurations. The larger optimistic
case has duplicate frames but no rollbacks in its observed schedule; the separate
`rollback-cascade` case requires actual rollback and has six committed reactions,
A=11/B=21/C=31 for additive counters. The assignment's set/increment 11/11/22
cascade is separately asserted in `tests/test_timewarp.c`.

Process cases use 100 inputs, A=100/B=5050, with one root or root/two-child brokers
and two native worker processes. Their normalized results match. The periodic
case has 1,000/250 activations and before-instant holding. Hybrid flat/nested cases
both give x=0.7 with the exact event at 0.3 s.

All counters, including grants, checkpoints/releases, iterations, retries,
accepted/rejected steps, retained/peak bytes, cancellation and transport frames,
are retained per run in `runtime.jsonl`. Representative counter rows follow;
zero counts are real zeros, not unavailable measurements. Process frame totals
count broker hops, so hierarchy intentionally increases that count.

| Workload | Advances / grants | Events / committed | Iterations / retries | Checkpoints / restores | Rollbacks / cancellations | Peak state bytes | Peak TW total bytes / frames (+,−) |
|---|---:|---:|---:|---:|---:|---:|---:|
| `jacobi-single-100000000ns` | 20 / 20 | 0 / 0 | 10 / 0 | 20 / 0 | 0 / 0 | 896 | 0 / 0, 0 |
| `jacobi-single-50000000ns` | 40 / 40 | 0 / 0 | 20 / 0 | 40 / 0 | 0 / 0 | 896 | 0 / 0, 0 |
| `jacobi-single-25000000ns` | 80 / 80 | 0 / 0 | 40 / 0 | 80 / 0 | 0 / 0 | 896 | 0 / 0, 0 |
| `jacobi-single-12500000ns` | 160 / 160 | 0 / 0 | 80 / 0 | 160 / 0 | 0 / 0 | 896 | 0 / 0, 0 |
| `jacobi-iterative-100000000ns` | 240 / 240 | 0 / 0 | 120 / 110 | 20 / 220 | 0 / 0 | 896 | 0 / 0, 0 |
| `jacobi-iterative-50000000ns` | 360 / 360 | 0 / 0 | 180 / 160 | 40 / 320 | 0 / 0 | 896 | 0 / 0, 0 |
| `jacobi-iterative-25000000ns` | 640 / 640 | 0 / 0 | 320 / 280 | 80 / 560 | 0 / 0 | 896 | 0 / 0, 0 |
| `jacobi-iterative-12500000ns` | 1052 / 1052 | 0 / 0 | 526 / 446 | 160 / 892 | 0 / 0 | 896 | 0 / 0, 0 |
| `gauss_seidel-single-100000000ns` | 20 / 20 | 0 / 0 | 10 / 0 | 20 / 0 | 0 / 0 | 896 | 0 / 0, 0 |
| `gauss_seidel-single-50000000ns` | 40 / 40 | 0 / 0 | 20 / 0 | 40 / 0 | 0 / 0 | 896 | 0 / 0, 0 |
| `gauss_seidel-single-25000000ns` | 80 / 80 | 0 / 0 | 40 / 0 | 80 / 0 | 0 / 0 | 896 | 0 / 0, 0 |
| `gauss_seidel-single-12500000ns` | 160 / 160 | 0 / 0 | 80 / 0 | 160 / 0 | 0 / 0 | 896 | 0 / 0, 0 |
| `gauss_seidel-iterative-100000000ns` | 140 / 140 | 0 / 0 | 70 / 60 | 20 / 120 | 0 / 0 | 896 | 0 / 0, 0 |
| `gauss_seidel-iterative-50000000ns` | 240 / 240 | 0 / 0 | 120 / 100 | 40 / 200 | 0 / 0 | 896 | 0 / 0, 0 |
| `gauss_seidel-iterative-25000000ns` | 400 / 400 | 0 / 0 | 200 / 160 | 80 / 320 | 0 / 0 | 896 | 0 / 0, 0 |
| `gauss_seidel-iterative-12500000ns` | 698 / 698 | 0 / 0 | 349 / 269 | 160 / 538 | 0 / 0 | 896 | 0 / 0, 0 |
| `adaptive-jacobi-0.001` | 228 / 228 | 0 / 0 | 114 / 43 | 304 / 86 | 0 / 0 | 1792 | 0 / 0, 0 |
| `adaptive-jacobi-0.0001` | 804 / 804 | 0 / 0 | 402 / 140 | 1072 / 280 | 0 / 0 | 1792 | 0 / 0, 0 |
| `events-registered_events-trace-0` | 0 / 0 | 2000 / 2000 | 0 / 0 | 0 / 0 | 0 / 0 | 0 | 0 / 0, 0 |
| `events-registered_events-trace-1` | 0 / 0 | 2000 / 2000 | 0 / 0 | 0 / 0 | 0 / 0 | 0 | 0 / 0, 0 |
| `events-conservative-trace-0` | 0 / 0 | 2000 / 2000 | 0 / 0 | 0 / 0 | 0 / 0 | 0 | 0 / 0, 0 |
| `events-conservative-trace-1` | 0 / 0 | 2000 / 2000 | 0 / 0 | 0 / 0 | 0 / 0 | 0 | 0 / 0, 0 |
| `events-optimistic-trace-0` | 0 / 0 | 2000 / 2000 | 0 / 0 | 2000 / 0 | 0 / 0 | 107752 | 332162 / 4000, 0 |
| `events-optimistic-trace-1` | 0 / 0 | 2000 / 2000 | 0 / 0 | 2000 / 0 | 0 / 0 | 107752 | 332162 / 4000, 0 |
| `rollback-cascade` | 0 / 0 | 7 / 6 | 0 / 0 | 7 / 1 | 1 / 1 | 920 | 2087 / 14, 2 |
| `process-root` | 0 / 0 | 200 / 200 | 0 / 0 | 0 / 0 | 0 / 0 | 0 | 0 / 0, 0 |
| `process-hierarchy` | 0 / 0 | 200 / 200 | 0 / 0 | 0 / 0 | 0 / 0 | 0 | 0 / 0, 0 |
| `multiple-rates` | 0 / 0 | 0 / 1250 | 0 / 0 | 0 / 0 | 0 / 0 | 0 | 0 / 0, 0 |
| `hybrid-flat` | 100 / 100 | 1 / 1 | 100 / 0 | 100 / 0 | 0 / 0 | 448 | 0 / 0, 0 |
| `hybrid-nested` | 10 / 10 | 1 / 1 | 10 / 0 | 10 / 0 | 0 / 0 | 1424 | 0 / 0, 0 |
| `reference-fmu-100000000ns` | 10 / 10 | 0 / 0 | 10 / 0 | 10 / 0 | 0 / 0 | 1048840 | 0 / 0, 0 |

`process-root`: 819 received, 818 forwarded broker frames; 1 orderly broker shutdowns.

`process-hierarchy`: 1641 received, 1638 forwarded broker frames; 3 orderly broker shutdowns.

The optimistic diagnostic buffer reports **23931 dropped diagnostic records**
in the 1,000-input traced case. Required messages and committed records are
retained; trace on/off committed hashes match. Speculative receipt/history memory
is allocated only by the optimistic policy. Ordinary numerical trials allocate
only their own state. No history was discarded to force commitment.

## External FMI and firmware evidence

Reference-FMUs **v0.0.39**, commit
`c8d4e6d90fa14be49d7622badf30e38eebea5e0a`, Dahlquist uses a fixed 0.1 s internal
Euler step. At one second the observed output is 0.3486784401 versus exp(-1),
error 0.0192010011. An exploratory 0.05 s communication step returned an actual
short boundary and was rejected with `numerical policy: early boundary requires
supported hybrid event recovery`. The rejected configuration and diagnostic are retained in
[`results/rejected-fmi`](../benchmarks/results/rejected-fmi/). It is not included as a successful timing row,
and no requested timestamp was substituted for actual progress. The native FMU
fixture separately validates exact event localization, short return and replay.

The real firmware comparison uses the FastDyn-owned C budget client directly
(`budget`) versus the same twelve 500000 ns grants through Tempo (`runtime`).
Both execute unchanged `world_rlc_gpio.elf`, instruction-count time shift=5,
from a fresh paused guest through 6000000 ns. Every actual reached deadline is
recorded and checked. Both include QMP coordination and exact stopping; startup
is excluded from native run time and retained separately as launch/run/cleanup
time. Tempo includes diagnostic recording. Both modes format their observed deadline lines after the measured loop. Neither is a free-running throughput baseline.
The raw files record twelve grants in both modes and twelve Tempo advance calls;
The instrumented follow-up counts QMP protocol messages and actual byte I/O; it does not equate stream reads with packets.

| Mode | Median ms | Range ms |
|---|---:|---:|
| Direct native budget | 9.582 | 8.518–11.968 |
| Tempo native runtime | 10.684 | 10.429–11.384 |

Tempo's measured median is **11.5% slower** in this run.
The ranges overlap, but this is not evidence for the historical sub-5% target.
No speedup is claimed. The sequential process topology and optimistic reference
policy are also substantially more expensive than the local registered-event
engine on these small fixtures. Correctness and fidelity are held explicit;
optional optimization was stopped after these measurements.

FastDyn revision `759cdc4`, patched QEMU `a30a2f7` against base
`51ae96fed4afb2bfb05538c27c509d3d98c1c34f`; exact binary, firmware and plugin
SHA-256 values accompany the raw data. Only loopback/single-host deployment was
available. Firmware virtual instruction time is not a hardware cycle model.

## Retained legacy benchmark

Median [min, max] milliseconds over the same five measured runs; all seven
scenarios use 200,000 windows. These are current legacy-path measurements, not
an accuracy comparison with V2 exact events or a speedup against old revisions.

| Scenario | Wall ms [min, max] | Advances | Deliveries | Dropped diagnostic records |
|---|---:|---:|---:|---:|
| bare scheduler, no ports (1 parts) | 5.531 [5.242, 6.048] | 200000 | 0 | 0 |
| bare scheduler, no ports (8 parts) | 44.915 [44.128, 46.854] | 1600000 | 0 | 0 |
| bare scheduler, no ports (64 parts) | 1619.795 [1556.508, 2021.327] | 12800000 | 0 | 0 |
| connected, values unchanged (8 parts) | 62.627 [62.057, 63.726] | 1600000 | 0 | 0 |
| connected, value every window (8 parts) | 153.541 [152.916, 154.233] | 1600000 | 1399993 | 0 |
| connected, selective trace (8 parts) | 265.388 [262.560, 268.693] | 1600000 | 1399993 | 2405690 |
| connected, full trace (8 parts) | 268.266 [265.968, 273.352] | 1600000 | 1399993 | 2405690 |

The fixed-capacity legacy trace overwrites old diagnostics in the traced cases;
that loss is reported explicitly. It does not remove routed simulation values.
Raw stdout includes windows, advances, deliveries, early returns and microsteps.


The firmware script explicitly selects the measured Tempo library using
`LD_LIBRARY_PATH` and records the same SHA-256 as the runtime measurements.
Earlier exploratory runs using the installed SDK library were excluded from this
report. `TEMPO_LIB` alone controls Python CFFI loading, not a native probe's RPATH.


## Firmware coordination counters

The follow-up `fastdyn-coordination` raw data supersedes the firmware timings
above; the earlier `fastdyn-delivery` run is retained as historical data, not
silently overwritten. Both native paths now count actual commands, decoded
incoming JSON frames, and sent/received bytes. The benchmark records run-only
deltas as well as totals including negotiation/initialization. Reading counters
performs no QMP I/O. The source-only fixture has no modeled events, checkpoints,
rollbacks or history; these are recorded as zeros. All twelve grants and observed
deadlines remain unchanged.

| Mode | Run commands | Run incoming frames | Run sent bytes | Run received bytes |
|---|---:|---:|---:|---:|
| budget | 60 | 84 | 2454 | 6562 |
| runtime | 72 | 96 | 2875 | 7593 |

The runtime's twelve additional queries check that no other owner advanced the
guest clock. Incoming counts include replies and asynchronous RESUME/STOP
messages; bytes include JSON framing. Seven-byte fragmentation in the native
protocol test does not inflate message counts. Full setup counters and every
measured repetition are retained in the raw files.
