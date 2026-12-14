# FastDyn-owned native integration

Apply the seven numbered patches in `patches/` to FastDyn base
`dd2205ca74d04f9de52aa25f97e23651fa279a24` with `git am`. They reproduce FastDyn
branch `tempo-native-adapter`, commits `743b726`, `b7122d8`, `fd93393`, `7f6d240` `a6a21d6` `759cdc4` and `936621b`. The adapter source
belongs to FastDyn; these are delivery patches, not a second adapter in Tempo.
FastDyn's resulting `docs/TempoNative.md` supplies complete build, firmware,
configuration-template, launch and test commands. Its optional Meson target
links only installed Tempo public headers/library. Tempo core has no dependency
on FastDyn or QEMU.

```sh
git -C "$FASTDYN_SOURCE" am "$TEMPO_SOURCE"/integrations/fastdyn/patches/*.patch
# Follow $FASTDYN_SOURCE/docs/TempoNative.md for the SDK and live build.
```

The first patch supplies a generic QEMU `run-until` patch against FastDyn's pinned
QEMU `51ae96fed4afb2bfb05538c27c509d3d98c1c34f`; the tested QEMU commit is
`a30a2f7`. It replaces remaining budget atomically while paused. The FastDyn core
fix restores its previously commented-out exact-stop API call. A live run before
that fix correctly rejected `exact=false`; configuration alone was not accepted
as capability evidence.

The supported profile is source-only conservative execution with optional exact
early-STOP observations. No modeled input ports, GPIO exchange, complete state
restoration, reset, numerical trials or optimistic firmware execution are claimed.
All repeated grant/STOP/query/exchange calls execute in C. Python's public
`run_config` only configures, launches and reaps the process group. The virtual
time model is instruction-count time (`shift=5`, 32 ns/instruction), not a hardware
cycle model. Unchanged repository firmware `world_rlc_gpio.elf` was used without
a world physics plugin.

## Observed evidence

`evidence/runtime.txt` records twelve exact half-millisecond grants through 6 ms.
`evidence/retarget.txt` records a positive early stop at 4803168 ns, replacement
of the outstanding 60 s budget, and actual reached time 5303168 ns. The particular
early-stop time depends on when the host pause request arrives; the invariant is
that the next deadline is the observed stop plus 500000 ns and is reached exactly.
The deterministic native protocol test fixes the early event at 300000 ns and
checks exactly one zero-delay reaction at `(300000,1)` and correct rescheduling.

GCC 9.5.0/Linux x86_64/Python 3.12: native protocol tests 12/12, address/undefined
sanitizers 12/12; full FastDyn unit suite 364 passed, 21 skipped; existing minimal
workload returned exit code 0. The broader suite required its CMSIS-SVD submodule,
matching QEMU headers and documented Python dependencies. No orphan live worker
remained after the smoke runner completed. No two-host deployment was tested.

SHA-256 of tested inputs:

| Input | SHA-256 |
|---|---|
| QEMU executable | `a03d590310fe5c8d01ddc6b3073ff3f2319a9b390bb765a9b2e41c55686dee74` |
| Firmware ELF | `4521c0b23de0752f28585d816ced108efb14caf64d326f95eab0ef60a0a149c9` |
| FastDyn core plugin | `c12634ad6b4aa7f259dff55f9870234a0c7a3182defc686696b3e5c652a98099` |

These are behavioral integration observations, not final performance measurements.


The third patch adds FastDyn's optional `fastdyn.tempo` setup-only Python plugin
for Tempo's public native factory registration. `runtime.plugins` loads it;
`type="fastdyn"` declares the socket, timeout and virtual-time resolution. The
same native descriptor executes every callback. The updated smoke launcher
accepts a Tempo configuration file, launches the guest with public `run_config`,
runs the Tempo CLI and reaps the guest process group. Complete reproduction
commands and the TOML are in FastDyn's resulting `docs/TempoNative.md`.

`evidence/configuration-trace.json` contains the live configured run's 36 runtime
observations, including twelve actual reached tags from 500000 through 6000000 ns.
`evidence/configuration.txt` is its CLI output. The QEMU and firmware inputs are
unchanged from the hashes above. Final FastDyn tests: 369 passed, 21 skipped;
17 native/plugin tests pass normally and under address/undefined sanitizers.
The deterministic peer separately verifies early-stop rescheduling and capability
rejections. Python configures only; it never polls QMP or handles an event/grant
inside this native execution path.


The fourth patch adds a direct native-budget timing mode to the existing probe.
It executes the same twelve exact grants as Tempo and prints monotonic run time
outside initialization. [Repeated measurements](../../docs/benchmarks.md) include
raw output and binary/firmware hashes for both modes. Native protocol/plugin
tests now include the budget mode (18 cases). The measured ranges overlap; no
speedup or general sub-5% overhead guarantee is claimed.


The fifth patch moves baseline output formatting outside the measured loop.
The measurement script selects the current Tempo shared library with
`LD_LIBRARY_PATH` and records its hash; `TEMPO_LIB` alone cannot change a C
executable's SDK runtime path. Final full FastDyn units passed 370 tests with
21 skips; the final probe was rechecked in all 18 native/plugin cases.


The sixth patch supplies native QMP message/byte counters and counter-bearing
benchmark output. The deterministic peer verifies the exact traffic totals,
and the optional CFFI getter checks version/size and nonmutating observation.
All 19 native/plugin cases pass normally and with address/undefined sanitizers.
The benchmark script retains run-only and whole-session counters separately.

## Managed fleet setup

The seventh patch adds guest ownership to the configuration plugin. A single
experiment can instantiate FMUs and launch FastDyn guests from embedded machine
settings, with automatic cleanup. See [the fleet example](fleet/README.md) and
`fleet/fleet.toml`. Its live verification ran 200 native FMU instances and 20 real
firmware guests through 2,640 grants, then checked QEMU/launcher reaping and
private-file removal. An abrupt-controller-exit test checks EOF cleanup. The
new downstream suite passes 25 native/plugin/lifecycle tests. Existing simulator
capability limits remain explicit; this adds managed setup, not GPIO coupling
or firmware snapshots.
