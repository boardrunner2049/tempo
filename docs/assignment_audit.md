# Assignment delivery audit

This audit maps the assignment's substantive sections to delivered mechanisms
and executable evidence. It supplements the individual T01–T35 mapping in
[acceptance.md](acceptance.md); passing the old scheduler tests alone is not the
completion criterion. The baseline revision, original failing reproduction and
milestone commits are retained in [runtime_inventory.md](runtime_inventory.md).

| Assignment section | Delivered mechanism and evidence |
|---|---|
| 1–3: scope, preparation, baseline | Native execution with Python setup only; baseline inventory records supplied revision, toolchain, build and original tests. Public policy families and supported combinations are enumerated in `support_matrix.md`. |
| 4: original causality failure | `test_causality.c` and `test_coordination.c` assert all three exact integrals, both registrations and unsafe-cycle rejection. New effects update grants before dependent execution; unknown bounds do not authorize progress. |
| 5: responsibilities and extensibility | Public `adapter.h`, `runtime.h`, `policy.h`, `coordination.h`, `state.h`; separate registry/exchange/coordination/state/policy/composition/transport modules. `external_policy_installed` builds outside the checkout against installed headers/library and unchanged participants. Version/size, ownership and failure contracts are documented in `runtime_api.md`. |
| 6: time, messages and visibility | Checked physical time/microsteps; distinct requests/grants/reached/commitment; open/closed boundaries; owned events and independent transport identity; explicit sampled interval views. `runtime`, `time`, `coordination`, `numerical`, `wire` and layout tests cover duplicate occurrences, overflow, payload limits and trial privacy. |
| 7: participant and policy contracts | Native V2 capability descriptors, lifecycle, bounded policy progress, event/evaluation separation, complete-state release and callback validation. `runtime`, `results`, `numerical` and adapter tests reject unsupported capabilities, regressions, overshoot and malformed results. |
| 8: compiled configuration | Indexed participants/ports/routes, SCC/dependency data, policy validation and separate director/deployment configuration. `test_runtime_config.py`, `test_process_config.py`, layout tests and runnable TOML examples exercise parsing, explain output, parity and setup errors. Unknown/inapplicable keys are rejected. |
| 9: events and conservative progress | Ordered event engine, replaceable bound provider, endpoint phases, sequence coverage and request ledger. `coordination`, `request_ledger`, `worker_session` and `process` cover equality, covered data, exact early returns and unresolved dependencies. |
| 10: numerical coupling | Public numerical input/publication/state services implement both sweep orders, both iterative methods, algebraic evaluation and private retry effects. `numerical` asserts all specified arithmetic tables, nonconvergence and decreasing-step continuous accuracy. |
| 11: periodic, adaptive, hybrid | Integer periods/phases, explicit before-instant holding, restored coarse/refined trials, exact boundary splitting and causal mode reactions. `periodic`, `numerical`, `hybrid` and `limits` assert activation tags, accepted/refused adaptive endpoints, minimum-step failure and x=0.7. |
| 12: semantic hierarchy | Composite participant delegates to retained local directors through public operations; boundary mappings preserve routed identities/tags. `composition`, `event_composition`, `ingress` and `hybrid` exercise flat/nested equivalence, three/deeper levels, 64-level resource limit, early export and full scope replay with newly received input. |
| 13: process transport | Explicit-endian bounded frames, native worker sessions, one authority, forwarding broker tree and original producer coverage. `wire`, `wire_records`, `broker`, `worker*`, `process` and Python deployment tests cover two workers/two child brokers, fragmentation, delay, duplicates, stale IDs, worker death and cleanup. Tested over loopback on one host. |
| 14: state and Time Warp | Independent receipt/tombstone ledgers, per-event checkpoints, aggressive queued cancellation, safe registered-event GVT, sorted committed results and memory/lead limits. `speculation`, `timewarp`, `results` cover the actual 11/11/22 cascade, anti-before-positive, duplicates, held ingress, reclamation/replay, provisional outcomes and alternate-order trace equivalence. |
| 15: real adapters | Native FMI fixture plus externally maintained Reference-FMUs v0.0.39 Dahlquist; actual short return, event mode and state replay. FastDyn-owned native adapter and patched QEMU execute repository firmware with observed deadlines and early-stop retargeting. Exact revisions, capabilities, commands and patches are in both adapter READMEs. |
| 16: observability/performance | Diagnostic/committed views, nested region metadata, grant dependencies, wire origin/epoch/coverage and failed-run export. Trace parity/drop tests and native QMP counter tests guard observational independence. `benchmarks.md` links repeated raw timings, counters, hashes and numerical fidelity, including slower cases. |
| 17–19: milestones, acceptance, delivery | Milestone commits/inventory, T01–T35 map, one-command acceptance runner, installed external policy, runnable examples, support matrix and captured validation logs. FastDyn changes remain downstream and are also delivered as patches. |

## Validation and boundaries

The final native implementation revision is `feb6d79`; subsequent documentation
and measurement commits do not change runtime behavior. A fresh acceptance build
at that revision passed 54/54 Meson tests, including the Python aggregate,
installed external policy and three external Reference-FMUs cases. FastDyn
`759cdc4` passed 371 unit tests with 21 skips. Focused address/undefined-sanitizer
runs cover the final grant, nested trace and process provenance changes; prior
full mechanism sanitizer logs remain retained. See [validation](../validation/README.md)
for captured outputs and scope rather than treating skipped jobs as passed.
An independent fresh build with FMI disabled passed 50/50 tests. The combined
acceptance command also passed all 19 downstream native adapter cases and the
live firmware run at twelve exact deadlines through 6000000 ns.

The matrix records profile restrictions explicitly. Autonomous concurrent
distributed Time Warp, unsupported mixed optimistic boundaries and numerical process execution are
rejected; no alternate policy is silently substituted. A hybrid parent supplies
the supported event-boundary coordination around continuous numerical children;
a purely registered-event director cannot claim that an opaque continuous child
has registered all future work. Periodic and optimistic composite directors are
not advertised. All required policy families have executable references without
claiming every cross-product of transport, hierarchy and restoration.

The real firmware evidence uses instruction-count virtual time, not a hardware
cycle model. Its source-only conservative profile does not establish full device
restoration. FMI support is the documented scalar profile, not arbitrary FMI
features. Two-host deployment was unavailable; no multi-host test is claimed.
Historical measurement directories and earlier validation outputs remain intact;
the current report identifies the actual measured library and adapter hashes.

The subsequent [distributed event implementation](distributed_timewarp.md) adds
coordinator-driven worker LPs, remote rollback and acknowledged commitment.
It does not enable autonomous concurrent workers or change real-adapter capabilities.
