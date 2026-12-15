# December correctness handoff: current status

This report concerns the P0–P4 repair handoff, not the later scheduler-family
assignment. Passing that later assignment's tests does not establish all of
this handoff's real firmware/plant gates.

## P0/P1 changes and evidence

The original three causality integrals already passed in both registration
orders. A new independent scripted-state matrix now covers pulse, fan-out,
zero/mixed/positive chains, independent sources, positive-delay feedback,
prediction invalidation, finish, end boundary, split run, reset and trace parity.
It exposed a real remaining failure: repeated same-time emissions reset the
legacy stall counter indefinitely. The repair makes the counter and microstep
closure persistent across calls until physical time advances.

The scheduler now checks equality of receiver/delivery time before slot writes,
reports source/receiver/route/time/grant context, and immediately harvests
notification outputs. Observation uses indexed correlated clauses and validates
mask/type/flag errors. Receiving reactions and multiple-input batch provenance
are explicit; filtered parents remain unknown. BREAK is rejected at setup.

Public additions: checked `tempo_trace_configure_subscriptions` and append-only
core event codes 19–21. C/Python event enums and CFFI agree; the binary trace
layout remains v1. Existing void subscription setup remains a fail-closed wrapper.
Reset trace tests normalize actual parent/membership identities as well as record
IDs rather than ignoring causal structure.

Run `meson test -C build repair causality scheduler trace compile python`.
The `repair` matrix runs 12 scenarios in both registrations and three trace
modes, twice through reset, plus finite-work, batch-provenance and invalid-config
checks. It asserts local callback times, analytic state and equal advancement
counts, with no universal fine-grained polling.

## P2/P3/P4 boundaries

P2's native scalar FMI adapter, fixture and external Reference-FMUs evidence
remain in `adapters/fmi/README.md`. No new firmware input capability is claimed.

P3 is **not complete**: the current FastDyn adapter is source-only. The managed
fleet demonstration proves lifecycle and clock grants, not actuator/plant/sensor
coupling. Native GPIO/ADC interaction suspension/input/resume semantics and a
single plant-time owner are required. FastDyn's coding conventions explicitly
require new generic SDK capabilities to be requested separately from core
maintainers. A concrete [maintainer request](../integrations/fastdyn/interaction_request.md)
is prepared; it has not been sent. The pinned world submodule was retrieved for
inspection, and its RLC fixture's shortened FMI signatures cannot be treated as
compatible with Tempo's official FMI-3 loader.

P4 has scheduler/trace measurements and the earlier source-only firmware budget
comparison. The requested equivalent-work coupled-firmware performance matrix
and a general 5% overhead result remain unestablished pending P3.
