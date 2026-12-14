# Delivery validation

These are captured command outputs from the final validation, not replacement
tests. Re-run `scripts/acceptance.py` as documented in `docs/acceptance.md`.

- `acceptance-with-adapters.txt`: reconfigured clean build, 54/54 Tempo tests,
  external Reference-FMUs cases, 18 downstream native/plugin tests and live
  FastDyn firmware reaching all twelve deadlines exactly. The same build had
  first been created from an empty directory with Meson 1.12.0/GCC 9.5.0.
- `core-without-fmi.txt`: independent clean build, optional FMI disabled, 50/50
  tests; Python's six optional FMI cases skip. No FastDyn or QEMU dependency.
- `sanitizer-native.txt`: 22 native mechanism/policy/adapter executables with
  address/undefined sanitizers and native leak detection enabled.
- `sanitizer-python.txt`: 45 focused configuration/process/FMI/native-factory
  cases against the sanitized library. Python-host leak detection disabled;
  address/undefined checks enabled. Pytest's quiet options print only dots.
- `fastdyn-units.txt`: 370 passed, 21 skipped in FastDyn's full unit suite.
  The later formatting-only probe change was rechecked by all 18 downstream
  native/plugin cases in the combined acceptance command.

Only loopback TCP and one host were available. Full commands, revisions,
capability limitations and acceptance mappings are in the implementation
inventory, adapter integration documentation and support matrix. Performance
raw data and hashes live separately in `benchmarks/results/`.

## Final observability audit

The earlier logs above remain historical records. The final runtime implementation
is Tempo `feb6d79`, with FastDyn `759cdc4`:

- `observability-clean-acceptance.txt`: fresh build, 54/54 tests including external
  Reference-FMUs and installed public-only policy compilation.
- `observability-fastdyn-units.txt`: 371 passed, 21 skipped; includes the new
  independently verified native QMP counter/ABI test.
- `grant-trace-acceptance.txt`, `grant-trace-sanitizer-native.txt` and
  `grant-trace-sanitizer-python.txt`: grant dependency/phase/stop records and
  nested region diagnostics, including trace on/off/reset equivalence.
- `wire-trace-native.txt`, `wire-trace-sanitizer-native.txt` and
  `wire-trace-sanitizer-python.txt`: process envelope provenance, bounded trace
  loss without semantic loss, readonly getters and failed-run trace export.
- `fastdyn-coordination-sanitizer.txt`: all 19 native protocol/plugin cases with
  address/undefined sanitizers, including fragmented-traffic counter validation.

Final measurement data is in `runtime-observability` and
`fastdyn-observability`. Both record the same measured Tempo library hash.
The section-by-section [assignment audit](../docs/assignment_audit.md) separates
implemented profiles from explicitly rejected combinations and unavailable
multi-host evidence.
- `observability-core-without-fmi.txt`: final independent fresh build with FMI
  disabled, 50/50 tests; core remains independent of FastDyn/QEMU and external FMUs.
- `observability-with-adapters.txt`: final combined acceptance command, 54/54
  Tempo tests, 19/19 FastDyn native protocol/plugin cases and live repository
  firmware reaching twelve exact deadlines through 6000000 ns. The native probe
  reports 72 run commands and 96 decoded incoming frames.

## Managed fleet follow-up

- `managed-fleet-acceptance.txt`: 54/54 normal Meson tests after the conservative
  unconnected-port correction and managed configuration changes.
- `managed-fleet-fmi-tests.txt`: 18 focused FMI/fleet cases, including 200 FMUs
  with sampled connections and exact hybrid mode boundaries.
- `managed-fleet-lifecycle-tests.txt`: 11 focused declaration/ownership tests,
  including the subsequently added interruption-during-setup case.
- `../integrations/fastdyn/fleet/evidence/`: 25 downstream adapter/setup tests,
  actual 200-FMU/20-guest scale result, rendered input, input/library hashes and
  abrupt-controller-exit check. The live verifier asserts actual guest reached
  tags, disappearance of QEMU PIDs, launcher exit and removal of private files.
