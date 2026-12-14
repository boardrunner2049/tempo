# Runtime implementation work record

## Baseline

Inspected revision: `0fe68f34fe08d050f7e84269bcb0226a9ba1c6da`.
The supplied `main` checkout was clean; implementation work is on
`tempo-runtime-policies`. No AGENTS.md was present in the checkout.
The reviewed assignment revision was not checked out over newer work.
Linux x86_64, GCC 9.5.0, Python 3.12.3, Meson 1.12.0;
existing `build` configuration: debugoptimized, C11, shared library.

Commands:

```
.venv/bin/meson compile -C build
.venv/bin/meson test -C build --print-errorlogs
.venv/bin/tempo-run examples/two_firmware.toml --explain
.venv/bin/tempo-run examples/two_firmware.toml --stats
```

Unmodified baseline: all six Meson tests passed (five native executables and
one Python suite). The example completed at 10 ms: 12 windows, 36 advances,
4 deliveries. Existing per-participant horizons and blocked-source handling
are newer than the assignment's reviewed revision and are retained.

The new `causality` regression failed before scheduler changes: both registration
orders delivered the 0 ns and 200000 ns delay cases at 1000000 ns, yielding an
integral of 1000000 instead of 1700000 and 1500000. The 1000000 ns delay control
passed. Opaque zero-delay cycles incorrectly reported success.

## Existing mechanisms and gaps

The native compiler resolves names, types, exclusive writers, routing and
zero-delay SCCs. The runtime has integer time, a delayed-value heap, trace
filters, early returns and reset. Python/C layout tests exist. These mechanisms
are reusable but do not constitute the assignment's full policy interface.

Value slots collapse repeated events; trace records are not simulation event
records. Prediction alone does not bound input-triggered outputs. Numerical
trial visibility, releaseable complete checkpoints, independent time fields,
open/closed bounds, public policy operations, director hierarchy, native
transport, commitment and real native adapters remain to be implemented.
The Python FastDyn demos are not evidence of a native adapter execution loop.

## ABI plan

M0 adds a capability bit without changing any structure layout. The stronger
AUTONOMOUS_BOUND contract is opt-in; PREDICT_NEXT retains its old meaning.
M1 requires version/size descriptors for participants, runtime services and
policies, plus owned event batches and checkpoint release. Keep legacy entry
points as explicitly documented compatibility APIs; do not reinterpret their
slot layout as the new event API. Update installed headers, CFFI and Python
layout tests together with that migration.

## Milestone file map and status

| Milestone | Planned implementation locations | Evidence/status |
|---|---|---|
| M0 | `src/scheduler/scheduler.c`, `tests/test_causality.c` | Three numeric outcomes and reversed registrations pass; opaque cycle diagnoses lack of progress. Legacy scheduler tests pass. |
| M1 | `include/tempo/{participant,policy,coordination,state}.h`, `src/routing/`, Python bindings | In progress: V2 descriptors, owned event exchange, policy lifecycle and local checkpoint ownership pass tests; interval/grant services remain. |
| M2 | `src/policies/`, `src/coordination/` | Event reference passes occurrence/microstep tests; validated open/closed grants, bound providers and coverage remain. |
| M3 | `src/state/`, `src/policies/`, native numerical fixtures | Pending numerical, periodic, adaptive and hybrid policies. |
| M4 | `src/composition/` | Pending composite director and state. |
| M5 | `transport/`, native worker/broker tools | Pending framing, coverage and process coordination. |
| M6 | `src/state/`, `src/policies/` | Pending LP histories, anti-messages, GVT and commitment. |
| M7 | `adapters/fmi/`, separate FastDyn repository | Pending native FMI and FastDyn evidence. |
| M8 | `examples/`, `benchmarks/`, docs, installed-header example | Pending external policy, acceptance command and measurements. |

This record is deliberately not a completion claim for M1–M8 or T01–T35.

## M0 validation

The normal Meson runner includes the new native `causality` executable.
Its 26 scenarios cover all three delays in both registrations, predictions
that must not authorize progress, valid autonomous promises, false promises
that must abort, and opaque cyclic rejection. The existing native scheduler
suite also covers coordinated mock cycles, with a new time-zero activity case.
No existing test assertion was weakened. Public structure layouts are unchanged.

The two-firmware example retains its baseline result and counters (10 ms,
12 windows, 36 advances, 4 deliveries). No performance improvement is claimed;
bounds are recomputed with a reference graph relaxation before each grant.
Performance measurements and incremental bound propagation remain future work.

Final M0 check: `.venv/bin/meson test -C build --print-errorlogs` passed
all seven registered suites (six native executables and the Python suite).
`git diff --check` passed. The complete assignment acceptance suite does not
yet exist; these results are not a claim that T04–T35 pass.

## V2 contracts and exact-event exchange increment

Added ABI/version-size descriptors, explicit event/sample connection metadata,
owned exact-message records, checked tag arithmetic, public runtime registry,
policy lifecycle, diagnostic/semantic records and releaseable participant state.
The reference event policy uses public headers/services only. The compiler and
delivery heap are shared with the legacy scheduler. Legacy layouts remain
unchanged and accidental V2/legacy execution is rejected.

The public-only native runtime tests demonstrate T04/T05/T06 event behavior,
registration-order equivalence, half-open end handling, reset, byte ownership,
callback failure isolation and checkpoint cleanup. CFFI generation and compiled
field-offset probes cover all new public structures. A separate address/undefined
sanitizer build passes the runtime tests.

M1 remains in progress: numerical input views, full region trials and public
validated advancement/grant services are still required. M2's complete event
reference exists, but its conservative bound-provider/coverage services and
opaque advancement tests remain outstanding. This does not advance M3–M8.
See `docs/runtime_api.md` for the exact implemented profile.

Validation for this increment: all nine normal Meson tests pass, including the
Python layout probe and `native_events_example`. The example prints
`sink count=2, last tag=3:1, committed events=3`. A separate build made with
`meson setup /tmp/tempo-v2-asan --buildtype=debug -Db_sanitize=address,undefined`
passes `meson test -C /tmp/tempo-v2-asan runtime native_events_example`.
`python3 tools/generate_ffi_v2.py --check` and `git diff --check` pass.
