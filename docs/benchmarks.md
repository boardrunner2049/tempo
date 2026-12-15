# Runtime performance and fidelity measurements

These measurements describe the implemented profiles, not a before/after
speedup. Five measured repetitions follow one warmup for every case. Raw runs,
configuration hashes, library/input hashes and machine/build metadata are in
[`benchmarks/results/runtime-observability`](../benchmarks/results/runtime-observability/)
and [`benchmarks/results/fastdyn-observability`](../benchmarks/results/fastdyn-observability/).
Tempo revision `feb6d79`, GCC 9.5.0, C11 `debugoptimized` (`-O2`, no sanitizer),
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
| `jacobi-single-100000000ns` | 8.184 [7.876, 10.991] | 0.19640955 |
| `jacobi-single-50000000ns` | 13.181 [12.626, 13.637] | 0.10217294 |
| `jacobi-single-25000000ns` | 23.631 [23.499, 24.276] | 0.052150486 |
| `jacobi-single-12500000ns` | 45.401 [44.096, 48.538] | 0.02635098 |
| `jacobi-iterative-100000000ns` | 38.402 [38.181, 38.631] | 0.23336717 |
| `jacobi-iterative-50000000ns` | 56.307 [56.090, 69.794] | 0.111347 |
| `jacobi-iterative-25000000ns` | 106.640 [101.498, 114.594] | 0.054439954 |
| `jacobi-iterative-12500000ns` | 172.227 [168.617, 181.358] | 0.026923095 |
| `gauss_seidel-single-100000000ns` | 7.893 [7.578, 8.268] | 0.11422382 |
| `gauss_seidel-single-50000000ns` | 13.404 [13.066, 16.238] | 0.057961212 |
| `gauss_seidel-single-25000000ns` | 24.459 [24.384, 24.912] | 0.029183547 |
| `gauss_seidel-single-12500000ns` | 46.713 [45.937, 47.116] | 0.014641303 |
| `gauss_seidel-iterative-100000000ns` | 25.213 [25.041, 26.369] | 0.23336717 |
| `gauss_seidel-iterative-50000000ns` | 43.052 [42.319, 58.327] | 0.111347 |
| `gauss_seidel-iterative-25000000ns` | 71.386 [70.976, 84.308] | 0.054439954 |
| `gauss_seidel-iterative-12500000ns` | 125.776 [124.815, 127.756] | 0.026923095 |
| `adaptive-jacobi-0.001` | 80.366 [78.788, 83.843] | 0.032342826 |
| `adaptive-jacobi-0.0001` | 275.513 [268.191, 280.861] | 0.0082951494 |
| `events-registered_events-trace-0` | 1067.912 [1029.125, 1073.339] | 0 |
| `events-registered_events-trace-1` | 1052.701 [1041.179, 1214.923] | 0 |
| `events-conservative-trace-0` | 3730.010 [3676.185, 3764.495] | 0 |
| `events-conservative-trace-1` | 3724.399 [3712.337, 3869.617] | 0 |
| `events-optimistic-trace-0` | 252373.382 [250113.849, 258721.006] | 0 |
| `events-optimistic-trace-1` | 252206.344 [249183.078, 260484.678] | 0 |
| `rollback-cascade` | 18.658 [18.077, 22.477] | 0 |
| `process-root` | 445789.685 [435298.470, 452487.259] | 0 |
| `process-hierarchy` | 657053.465 [646939.668, 659133.838] | 0 |
| `multiple-rates` | 123.869 [122.175, 126.831] | 0 |
| `hybrid-flat` | 50.336 [49.939, 51.661] | 4.4408921e-16 |
| `hybrid-nested` | 64.123 [62.034, 73.034] | 4.4408921e-16 |
| `reference-fmu-100000000ns` | 14.583 [12.290, 21.140] | 0.019201001 |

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
supported hybrid event recovery`. It is not included as a successful timing row,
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
QMP commands, decoded frames and actual byte I/O are instrumented separately;
stream reads are not counted as packets.

| Mode | Median ms | Range ms |
|---|---:|---:|
| Direct native budget | 9.263 | 8.562–12.973 |
| Tempo native runtime | 10.959 | 10.234–24.780 |

Tempo's measured median is **18.3% slower** in this run.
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
| bare scheduler, no ports (1 parts) | 5.617 [5.186, 5.884] | 200000 | 0 | 0 |
| bare scheduler, no ports (8 parts) | 46.117 [45.677, 49.974] | 1600000 | 0 | 0 |
| bare scheduler, no ports (64 parts) | 1644.115 [1554.104, 2575.685] | 12800000 | 0 | 0 |
| connected, values unchanged (8 parts) | 62.503 [62.069, 107.332] | 1600000 | 0 | 0 |
| connected, value every window (8 parts) | 155.064 [151.147, 198.512] | 1600000 | 1399993 | 0 |
| connected, selective trace (8 parts) | 267.198 [264.633, 455.987] | 1600000 | 1399993 | 2405690 |
| connected, full trace (8 parts) | 263.526 [263.198, 491.898] | 1600000 | 1399993 | 2405690 |

The fixed-capacity legacy trace overwrites old diagnostics in the traced cases;
that loss is reported explicitly. It does not remove routed simulation values.
Raw stdout includes windows, advances, deliveries, early returns and microsteps.

## Firmware coordination counters and provenance

Both scripts measured the same Tempo library SHA-256:
`3277454f15e5d5548a81e6225f377a442b09238ab220cd9c75cb454f2717817e`.
The firmware script sets `LD_LIBRARY_PATH` explicitly; `TEMPO_LIB` alone cannot
override a native probe's installed SDK RPATH. Earlier result directories remain
historical records, including `runtime-delivery`, `fastdyn-delivery` and
`fastdyn-coordination`; their timings are not mixed into these tables.

The native probe records run-only deltas and setup-inclusive totals. Reading
counters performs no I/O. All twelve actual deadlines are checked in every run.
The source-only firmware fixture has zero modeled event deliveries, checkpoints,
rollbacks and history allocation, recorded explicitly in the raw data.

| Mode | Run commands | Run incoming frames | Run sent bytes | Run received bytes |
|---|---:|---:|---:|---:|
| budget | 60 | 84 | 2454 | 6538–6562 |
| runtime | 72 | 96 | 2875 | 7569–7593 |

The twelve additional runtime queries check that no other owner advanced the
guest clock. Incoming frames include replies and asynchronous RESUME/STOP;
bytes include JSON framing and variable-length host diagnostic fields; ranges
cover all five measured repetitions. The fragmented native protocol tests independently
count peer traffic and verify that seven-byte reads do not inflate message counts.
The rejected external-FMU exploratory configuration is retained in
[`results/rejected-fmi`](../benchmarks/results/rejected-fmi/).

## Distributed event Time Warp follow-up

Run `TEMPO_LIB=$PWD/build/libtempo.so .venv/bin/python benchmarks/run_distributed_timewarp.py`
with the debugoptimized build. Raw metadata, input hash, three repetitions,
statistics and committed-trace hashes are in
[`results/distributed_timewarp.json`](../benchmarks/results/distributed_timewarp.json).
This tiny fixture measures **configuration, process launch, execution and cleanup**
for the same 20 ms workload, trace enabled, duplicate messages and held early input.
TCP uses the example's deliberately fragmented 7-byte IO budget and three brokers.

| Execution | Median wall seconds | Min–max seconds |
|---|---:|---:|
| In process | 0.000432 | 0.000349–0.057456 |
| TCP worker processes | 0.850150 | 0.849462–0.862329 |

Both produced identical committed records and counter outputs `(11,21,31)`,
eight provisional events/checkpoints, two rollbacks/cancellations and six
committed events. TCP forwarded 360 broker frames, reclaimed all eight model
checkpoints and shut down all three brokers. This additive-counter fixture is
separate from the native set/store cascade asserting `(11,11,22)`.
The first local repetition includes library-loading overhead; all raw timings
are retained. No parallel speedup or large-federation scaling claim follows
from this process-isolation fixture. Peak tracked history was 3007 local versus
3695 remote bytes; transport receipt storage has its own limits.

## Legacy trace predicate repair

`benchmarks/run_trace_filters.py` builds the trace implementation from commit
`46919db` and the working-tree repair with identical `cc -std=c11 -O2` options.
It emits 50,000 selected records against 1, 100 and 10,000 correlated clauses,
retaining 16 and explicitly counting 49,984 overwritten records in each case.
Three repetitions include setup and execution separately in
[`trace_filters_repair.json`](../benchmarks/results/trace_filters_repair.json).

| Clauses | Prior median seconds (range) | Indexed median seconds (range) |
|---:|---:|---:|
| 1 | 0.000359 (0.000313–0.000802) | 0.000430 (0.000418–0.000480) |
| 100 | 0.004251 (0.003953–0.004310) | 0.000610 (0.000596–0.000902) |
| 10,000 | 0.251748 (0.249014–0.254578) | 0.001051 (0.000962–0.001124) |

The single-clause median is slower. The large-clause improvement measures avoiding
unrelated predicate scans, not end-to-end simulation speed or the real firmware
5% target. The workload's selected-record count and retained payloads are checked
by the benchmark executable; setup allocation/sorting costs remain in the raw
results. Compiler/OS metadata and both source hashes are recorded.
