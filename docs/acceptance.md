# Runtime acceptance evidence

Run from a checkout with the development dependencies installed:

```sh
python3 -m venv .venv
.venv/bin/python -m pip install -e '.[dev]'
.venv/bin/python scripts/acceptance.py
```

The script builds a fresh `build-acceptance` directory on first use and runs the
normal Meson suite, including CFFI/layout, Python/TOML, process cleanup, runnable
examples and a separately installed/compiled external policy. It checks Python
requirements first so the Python aggregate cannot silently disappear. A C-only
core build remains available independently with `-Dfmi=disabled`.

For the external FMU, use the pinned build/download commands in
[the FMI README](../adapters/fmi/README.md), then:

```sh
.venv/bin/python scripts/acceptance.py --fmi-reference /absolute/Reference-FMUs-build/temp/Dahlquist
```

FastDyn and patched QEMU are separate repositories/builds. Apply the delivered
patches and follow [the exact SDK, firmware and launch commands](../integrations/fastdyn/README.md).
The acceptance script can also run its native protocol/plugin tests and live run:

```sh
PKG_CONFIG_PATH=/absolute/tempo-sdk/lib/x86_64-linux-gnu/pkgconfig \
.venv/bin/python scripts/acceptance.py \
  --fmi-reference /absolute/Reference-FMUs-build/temp/Dahlquist \
  --fastdyn /absolute/FastDyn --fastdyn-python /absolute/fastdyn-venv/bin/python \
  --fastdyn-config /absolute/rendered-guest.toml \
  --fastdyn-probe /absolute/fastdyn-build/adapters/tempo/fastdyn_tempo_probe
```

Use a fresh QMP socket and RAM path in the rendered guest configuration. The
FastDyn job requires its installed Tempo/json-c SDK and Python dependencies;
core acceptance does not require FastDyn, QEMU, network downloads or an external
FMU. Optional jobs are never described as having run merely because core passes.
The live retarget case has its own command in FastDyn's `docs/TempoNative.md`.

## Assignment-to-test map

Names are Meson tests unless a Python filename or integration path is given.
Each native test contains multiple behavioral assertions; the count of Meson
executables is not the count of acceptance requirements.

| ID | Executable evidence and checked behavior |
|---|---|
| T01 | `causality`, `coordination: causality_cases`: all three delays and exact integrals |
| T02 | Same cases in both registration orders; native `process` repeats them remotely |
| T03 | `causality`, `coordination`: unknown cyclic progress rejected without invented delay |
| T04 | `runtime: repeated_events_and_reset`: identical occurrences both consumed |
| T05 | `runtime`, `event_composition`: causal microsteps, unchanged physical time |
| T06 | `runtime: nonquiescent_cycle`: bounded cycle diagnostic |
| T07 | `numerical: algebraic_loop`: 8/7 and 2/7, clocks unchanged |
| T08–T10 | `numerical: arithmetic_tables`: both Jacobi host orders, both GS orders, both iterative endpoints |
| T11 | `numerical: divergent_iteration`: nonconvergence with no accepted outputs |
| T12 | `numerical: private_effects_and_failure`, `hybrid: rejected_export_history`: discarded effects stay private |
| T13 | `hybrid: exact_input_and_same_time_mode`: x=0.7 and causal mode reaction |
| T14 | `periodic`: eight and two activations over [0,8 ms), phase and hold semantics |
| T15 | `numerical: adaptive_exact_table`, `adaptive_limits_and_reset`: refined values, actual reduced reached time and minimum-step failure |
| T16 | `coordination: open_boundary_collects_all_equal_arrivals`, `coverage_and_equality` |
| T17 | `coordination`, `request_ledger`, `worker_wire`, `worker_session`: covered data before effective progress |
| T18 | `coordination: separate_time_fields_and_failures`: request 10, grant 8, reached 7.3; malformed results rejected |
| T19 | `event_composition: exported_output`, `hybrid: delegated_boundaries`: child effect exposed at original boundary |
| T20 | `event_composition`, `composition`: normalized flat/nested equivalence; up to 64 director levels |
| T21 | `process`, `broker`, `test_process_config.py`: root vs root/two-child topology, two native workers, fragmented/delayed frames |
| T22 | `wire`, `request_ledger`, `worker_session`, `process`, `test_process_config.py`: malformed/stale/duplicate traffic and worker failure cleanup |
| T23 | `timewarp: cascade`, `speculation: replay`: real provisional 1/1/2, rollback to 11/11/22, sink sees 22 once |
| T24–T25 | `timewarp: cascade` variants: anti-before-positive and duplicated positive/negative messages |
| T26 | `timewarp: cascade`: held tag-5 input caps GVT during provisional execution |
| T27 | `timewarp: prefix_reclamation`: committed prefix reclaimed, earliest uncommitted work still replayable |
| T28 | `timewarp: limits`, `memory_limit`, `speculation: malformed_and_memory`: safe pauses/resource errors |
| T29 | `timewarp: cascade`, `equal_tag`, `generated_timers`: alternate dispatch/transport orders match committed reference |
| T30 | `event_composition: tree_restoration`, `ingress`, `hybrid: delegated_scope_replay`: retained new input, complete nested state |
| T31 | `timewarp` trace/reset variants, `runtime`, `trace`, Python trace parity tests |
| T32 | `fmi` plus external `fmi_reference*`; FastDyn native tests and live evidence/commands in integration bundle |
| T33 | `external_policy_installed`: install, copy source outside checkout, public-only compile/link, unchanged native participants |
| T34 | `runtime`, `numerical`, `hybrid`, `composition`, `results`, `timewarp`, Python config tests: policy/capability mismatches |
| T35 | `time`, `runtime: time_contract`, `bytes_are_owned_and_bounded`, `wire`, `limits`: overflow/ownership/payload boundaries |

The continuous accuracy test (`numerical: accuracy_refinement`) and the raw
[measurement runs](benchmarks.md) compare decreasing steps with cosh/sinh.
This is separate from fixed-point residual convergence. End-boundary tests
leave exact events at `(end,0)` unexecuted while reporting continuous state at end.
The [support matrix](support_matrix.md) records rejected combinations; none is
silently replaced with another policy.

The [section-by-section delivery audit](assignment_audit.md) also covers contracts,
ownership, configuration and performance requirements beyond the numbered tests.
Captured outputs and their exact scope are indexed in
[validation/README.md](../validation/README.md).

## Distributed Time Warp follow-up

The normal runner additionally registers `distributed_timewarp` and
`test_distributed_timewarp.py`. These cover the exact three-worker cascade,
anti-before-positive, delayed cancellation, duplicate frames, GVT with held
messages, reclaimed-prefix replay, checkpoint ownership/budgets, failed
commitment publication, broker-tree equivalence and worker cleanup.
See [the implemented distributed profile](distributed_timewarp.md); autonomous
concurrent worker dispatch and crash recovery are not claimed.

The separate December repair handoff now has a `repair` target: analytic pulse,
fan-out/chains, independent sources, positive feedback, input-invalidated prediction,
finished output, inclusive legacy end, split/reset and observation parity. It
also detects repeated same-instant emissions across scheduler calls, validates
correlated filter setup, and checks single/multiple-input causal provenance.
See [P0–P4 status](repair_handoff_status.md) for real-integration gates that are
not implied by these core tests.
