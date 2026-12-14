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
