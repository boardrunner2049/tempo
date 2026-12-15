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
| M1 | `include/tempo/{participant,policy,coordination,state}.h`, `src/routing/`, Python bindings | In progress: V2 descriptors, owned event exchange, policy lifecycle and local checkpoint ownership pass tests; validated grant services exist; numerical interval views/region trials remain. |
| M2 | `src/policies/`, `src/coordination/` | Local event and conservative profiles pass occurrence, grant, closure and coverage tests; worker transport evidence is tracked under M5. |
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

## Conservative coordination increment

Added replaceable intrinsic bound providers; native request/grant/reached
services; pre-event/closed phase validation; epoch and producer-sequence receipt
ledgers; pending channel promises gated by coverage; and a public-only
conservative policy. Producer sequence allocation is outside local snapshots.
Outputs are registered and checked against promises before progress statements.
A later coverage watermark cannot mask violation of an older promise.

The V2 source/integrator suite exercises the three required delays in both
registration orders, truthful bounds and non-authoritative predictions,
reset/replay, coordinated known cycles and rejected opaque cycles. It retains
exact receive tags and numeric integrals. Additional cases exercise T16/T17 at
the channel ledger, T18 through actual native adapter calls, stale requests,
false promises, overshoot and bounded impossible waits. The same event adapters
run under event and conservative policies without source changes.

M1 still needs numerical input views and complete region trials; those are the
next common services needed for M3. The local event/conservative execution
portion of M2 now has executable evidence. Transport-level coverage and broker
failure evidence remain M5 work, not something proved by the local ledger test.

Validation: all eleven normal Meson tests pass. The augmented native equality
case also passes separately: two advances emit at one production tag, the first
leaves it open, and no consumer callback runs before both effects exist.
Address/undefined-behavior sanitizer tests pass for `runtime`, `coordination`,
`native_events_example` and `native_conservative_example`. Generated CFFI
checks, compiler layout probes and `git diff --check` pass. The conservative
example prints the same `sink count=2, last tag=3:1, committed events=3` result.

## Numerical exchange and trial increment

Added `include/tempo/numerical.h`, native view/trial services in
`src/runtime/numerical.c`, and a director in `src/policies/numerical.c` that uses
only public headers. Views own samples/provenance independently of restoration;
whole-runtime trials checkpoint all participants and keep candidate effects
private. Queues stay unchanged until acceptance. New public declarations are
installed and generated into CFFI, with a compiler layout probe for the numerical
configuration. Legacy ABI layouts remain unchanged.

Executable behavior now covers the exact Jacobi/Gauss–Seidel tables in both
orders, both iterative solutions, same-time algebraic evaluation and divergent
iteration (T07–T11). Trial tests exercise private candidate timers, restoration
after failure, and exact-once acceptance of the timer (part of T12). The native
example uses unchanged integrator adapters under all four method combinations.
Tests also compare errors under step refinement against the analytic solution.
See `docs/numerical.md` for the profile, ownership and commands.

This completes the initial numerical views and smooth whole-region trial slice
of the common M1 services. It does not complete M3: early-boundary recovery,
periodic/multirate execution and step doubling remain. Nested provisional trial
acceptance is needed before implementing the adaptive controller. Numerical
TOML/Python setup, composite/runtime hierarchy, process transport, Time Warp,
real adapters and final extension/performance delivery remain outstanding.

Validation before the runnable example addition: all twelve normal suites
passed, including Python/CFFI layout checks; address/undefined-behavior builds
passed `numerical`, `runtime` and `coordination`. Final example and subsequent
focused checks are recorded below when run.

Final focused verification: the numerical test and all four native numerical
examples pass in normal and address/undefined-behavior builds. Generated CFFI
and whitespace checks pass. The complete twelve-suite run above preceded
the addition of those four separately verified example registrations.


## Adaptive numerical increment

The preceding goal turn made verified progress: it committed conservative
coordination and numerical trial/director implementations. This increment
extends the existing trials into a bounded stack, with provisional child
acceptance and suffix-owned effects. It adds step doubling to the same numerical
director for all four coupling variants, using owned coarse values and fresh
midpoint input views. Committed clocks remain at the outer baseline until the
refined interval is accepted. Request/grant/result and diagnostic identities
retain their separate meanings through nesting.

T15 and the exact Section 11.2 adaptive table now have native assertions,
including the first accepted time after a rejected attempt. Additional evidence
covers budget fairness, all coupling/order combinations, midpoint visibility,
end clipping, growth/minimum/retry limits, and checkpoint cleanup during partial
initialization, advance failure, reset failure and depth exhaustion. The native
numerical example accepts `--adaptive`. Full validation results are recorded
below after the run. Periodic and hybrid portions of M3 remain outstanding;
this does not advance the completion status of M4–M8.

Validation: all eighteen registered Meson tests passed, including Python/CFFI
layout checks and both adaptive examples. The address/undefined-behavior build
passed numerical, runtime, coordination and both adaptive example tests. After
adding an explicit end-boundary regression, the numerical suite passed again
in both builds: state reaches `end` without consuming the queued event at
`(end,0)`. Generated declarations and whitespace checks pass. No distributed or
external-simulator claim follows from these local tests.

## Periodic and multirate increment

The preceding increment was verified progress: adaptive step doubling and
nested provisional trials were committed as `14c4df5`. The next M3 slice adds
an actual periodic activation capability/callback, a public versioned activation
configuration and a public-only periodic policy. Native runtime services lazily
register integer period/phase ticks in the existing queue, freeze sampled values
before an instant's reactions, and hold inputs across different rates with
provenance. The input resolver now uses compiled input-writer indices. New
headers, CFFI declarations, Python enums and layout probes are updated together;
legacy participant layouts are unchanged. V2 development descriptors enforce
the new adapter size rather than reinterpreting older development layouts.

Native tests exercise T14 in both registrations, floating-point/integer/byte samples, initialization versus first tick, explicit phases/nonzero starts,
exact events and causal microsteps between ticks, event-before-tick sampling,
reset, normalized semantic records, trace-off/on equivalence, a portless clock,
and end/overflow cases. Unsupported timing and implicit-conversion combinations
fail explicitly. `examples/native_periodic.c` demonstrates the required 1 ms
and 4 ms rates. See `docs/periodic.md` for semantics and exact commands.

Hybrid localization/recovery remains the major unfinished M3 behavior. This
increment does not complete hierarchy, transport, optimistic execution, real
adapter integration or the final control-plane/extension/performance delivery.
Validation results are appended after the normal and sanitizer runs finish.

Validation: all twenty registered Meson tests passed, including native/Python
ABI layout checks and the periodic example. A separate address/undefined-behavior
build passed `periodic`, `native_periodic_example`, `runtime`, `numerical` and
`coordination`. Generated CFFI and whitespace checks pass. The example prints
`A ticks=8; B ticks=2; B samples=1,5` and asserts every activation timestamp.

## Hybrid execution increment

Starting from periodic commit `8aa90b0`, this M3 increment adds the native
hybrid director and a separate complete boundary-discovery adapter contract.
It reuses public numerical trial and event services, restores an entire region
after an earlier boundary, redetects private effects at their original tags,
and processes exact reactions before resuming continuous evolution. Registered
event-only participants share the region without fake continuous callbacks.
Owned semantic effect views survive restoration and prevent numeric residuals
from concealing changed discrete histories in iteration or step doubling.
V2 descriptor sizes, CFFI declarations, capability enums and layout tests change
together; legacy layouts remain unchanged. See `docs/hybrid.md` for ownership
and the complete-discovery promise adapters must actually implement.

Evidence includes T13's exact integral and same-time mode change, the original
three delays in both registrations through actual trial restoration, private
effect rejection, reset/replay, zero-time discovery, request/grant/early-result
separation, adaptive and iterative paths, and bounded malformed-contract
failures. Both native hybrid examples print `x=0.700000000`, input time
`300000000 ns` and reached time `1000000000 ns`. All 23 registered Meson tests
passed, including Python/CFFI checks. Address/undefined-behavior builds passed
`hybrid`, `numerical`, `runtime`, `coordination`, `periodic` and both hybrid
examples. Generated-declaration and whitespace checks passed.

This profile requires all external ingress registered before execution, complete
restoration, and explicit boundary discovery. It rejects required periodic
rates and unsupported sampled delay/resolution combinations. High-level
Python/TOML policy configuration remains unfinished. M4–M8 still require actual
composites, process brokers/workers, Time Warp, real FMI/FastDyn evidence,
installed external-policy proof and final performance/delivery artifacts.

## M4 prerequisite: bounded child-director execution

The previous increment committed tested hybrid behavior as `792a8c6`. Inspection
for real hierarchy exposed a missing execution control: a child could only run
to its configured end. Added public execution ceilings independent of that end,
with native dispatch/grant/trial enforcement and resumable WAITING behavior in
all existing policies. No adapter or event timestamp is rewritten. Limits cannot
change while a trial or irrevocable grant is outstanding, or retract already
completed reactions. Checking prior event closure uses a retained maximum time,
not a scan of the growing semantic trace on every ceiling change.

The new native limit suite verifies event/conservative/periodic/numerical/hybrid
profiles, fixed and adaptive paths, exact endpoint deferral, stateful resumption,
reset retention, and an explicit request 20 / grant 6 / reached 6 case. This is
working common infrastructure for M4, not completed semantic hierarchy: child
runtime ownership, public boundary mappings, composite state and the required
flat/nested evidence remain next. No completion status changes for M5–M8.

Validation: the complete 24-test Meson run passed, including Python/CFFI.
After adding outstanding-grant/trial assertions and replacing history scanning
with the closure watermark, the six affected native suites passed again in
both normal and address/undefined-behavior builds. Generated declarations and
whitespace checks passed. No hierarchy-equivalence claim is made yet.

## M4 state prerequisite: provisional runtime scopes

After verified ceiling commit `d05a3b0`, this increment adds complete local
runtime scopes rather than attempting to restore a composite through leaf-only
snapshots. A scope owns child participant checkpoints, a director token, pending
messages, completion/ceiling state and a retained semantic-record boundary.
Public policy descriptors now have optional save/restore/release callbacks;
event and numerical/hybrid policies implement them. The descriptor size, public
headers and generated CFFI change together. Periodic/conservative scope creation
is rejected until their additional state is covered.

Local steps/events remain provisional inside a scope: committed clocks and
public semantic records do not advance. Nested acceptance remains provisional;
outermost acceptance exposes records once. Rewind cleans an interrupted numerical
trial, restores director/model/queue state and retains the scope for replay.
Transmission allocation and diagnostic history remain outside restoration.
Boundary-discovery readiness is now explicitly included in participant snapshots.
The initial profile permits no live external ingress, so restoring the private
queue cannot discard newly received inputs. It is not yet a composite boundary
ingress ledger or a Time Warp protocol.

`test_scopes.c` verifies pending self-event replay, logical-key preservation with
fresh transmission IDs, restored local FINISHED state, nested acceptance and
rejection, private committed records, numerical/adaptive/hybrid state, interrupted
adaptive trial cleanup, a 64-level scope limit, capability diagnostics, reset and
destruction. The full 25-test Meson run passed including Python/CFFI; seven focused
suites passed under address/undefined-behavior sanitizers. Expanded scope cleanup,
depth and rejection cases also passed in normal and sanitizer builds. Generated
CFFI and whitespace checks pass. Composite ownership/port mapping, live parent
input preservation and flat/nested execution evidence still remain in M4; this
increment does not claim that milestone complete or change M5–M8 scope.

## M4 sampled composite increment

Building on committed runtime scopes (`60322f3`), this increment adds actual
owned child runtimes and directors through `tempo_composite_bind`. Boundary
maps are indexed and validated; runtime execution uses public advance ceilings,
sampled input binding, value inspection and scope services. Parent and child
plans remain distinct. Restoration recurses through director/model state and
locally accepted steps. Capabilities are intersected with actual child/director
support, and ownership transfers only after successful binding.

Numerical evidence now includes flat/nested endpoint equivalence, different
parent/child exchange policies, iterative Jacobi/GS across several director
levels, preserved sample provenance, reset and one destruction per leaf. A
64-level tree executes; a 65th level, double adoption and ambiguous maps are
rejected. A child lacking restoration prevents a false composite capability.
A bounded-child-execution failure restores the leaf's starting state. The native
composition example switches the two-model child's director while keeping the
parent and leaf implementations unchanged, returning the expected `(2,2.5)` or
`(2,3)` at `0.5 s`.

The complete 26-test run passed before registering two additional composition
examples; both examples and expanded composition tests passed separately. Six
focused suites passed with address/undefined-behavior sanitizers. The final
expanded composition/example sanitizer result is recorded below. Public headers,
installed lists, generated CFFI and layout tests were updated together.

M4 is still incomplete: this binding profile explicitly rejects exact boundary
mapping and hybrid/event/conservative child modes. Event identity-preserving
routing, early external interactions, valid derived output bounds, live parent
input retention and flat/nested committed event equivalence are still required.
M5–M8 and final control-plane/measurement delivery remain unchanged in scope.

Final focused verification: the expanded composition test and both native
composition examples pass in the address/undefined-behavior build as well as
the normal build. Initial-child validation also rejects already accepted work
and required periodic/fixed-step contracts that the sampled wrapper cannot
represent. Generated-declaration and whitespace checks pass.

## M4 exact-ingress retention increment

The previous turn committed tested sampled hierarchy as `63e97ff`. This change
adds the exact routed-input service needed before exposing composite event
ports. Native process-wide instance allocation prevents independent runtimes
from reusing IDs. Routing preserves source metadata, tags, identity, causality
and semantic keys while remapping only receiver coordinates. A bounded ingress
ledger owns bytes and duplicate knowledge outside snapshots. Newly received
inputs pause forward work until scope rewind incorporates them. Explicit
ancestor rewind can recover before an input that precedes a younger checkpoint.
Committed clocks and semantic trace gating remain unchanged.

New native evidence covers an input retained after provisional local completion,
inputs arriving during a numerical trial, repeated replay, byte ownership,
unchanged message identity/timing, identical occurrences in reverse arrival
order, duplicate/conflict handling, stale receiver epochs, malformed keys and
bounded ledger retention. Provisional routed inputs are explicitly rejected
until cancellation is implemented. This is an input retention mechanism, not
Time Warp or a claim of completed exact-event composite scheduling. Full event
boundary mapping, output routing/bounds and mixed event/numerical director
examples remain M4 requirements; M5–M8 remain open.

Validation: all 29 registered Meson tests passed, including Python/CFFI. Six
focused suites passed under address/undefined-behavior sanitizers. Subsequent
ingress cases covering same-physical-time stragglers by microstep and semantic
key passed in normal and sanitizer builds. Replay-boundary validation now uses
a saved semantic-key watermark instead of scanning the full committed trace
on every receipt. After that change, five affected native suites passed again;
ingress/scopes sanitizer checks passed. Generated declarations and whitespace
checks passed.

## M4 registered-event director selection and incoming boundaries

Following ingress-ledger commit `5a9d741`, this increment connects actual event
child directors to parent event selection through public EVENT_DIRECTOR hooks
and explicitly budgeted runtime progress. Parent dispatch executes one selected
leaf reaction; wrappers add no microstep or semantic reaction. Input maps route
parent connections to final child inputs while retaining the occurrence's
identity and tags and applying modeled delay only once. Initial hierarchy
compilation assigns common leaf-name ordering IDs and rejects ambiguous names
or colliding seed keys. Child directors remain separate executable runtimes.

The native event-composition test compares normalized committed records and
causal references against a flat graph, checks independent registration order,
child batch fairness, zero/positive-delay parent inputs, same-time reactions,
identity retention, reset/replay, half-open end and bounded descendant cycles.
The full 30-suite build/test run passed; six focused suites passed with
address/undefined-behavior sanitizers. Expanded ordering/validation tests passed
again in normal and sanitizer builds; final deep-hierarchy verification is
recorded below. Header, Python capability and CFFI changes are synchronized.

M4 remains incomplete. This first registered-event binding has input boundaries
only; outgoing exact exports and mixed event/hybrid/numerical nesting remain
required. Whole-event-tree restoration is explicitly not advertised yet.
Conservative/periodic/hybrid parent coordination is rejected during setup for
this profile, and initialization must register events rather than emit outputs.
The remaining M5–M8 work and original assignment scope are unchanged.

Final verification: the expanded event hierarchy test, including the 64-level
flat/nested comparison and incoming modeled connections, passes in normal and
address/undefined-behavior builds. Generated declarations and whitespace checks
pass. No child-to-parent output-export or mixed-director claim follows from
these tests.

## M4 child output exports and sibling event routing

Following `cc5928b`, event output maps now alias child outputs through arbitrary
configured wrapper depth. Hierarchy compilation resolves leaf outputs to indexed
local and exported destinations. A modeled connection applies its delay once;
wrapper traversal does not generate an event, microstep or transmission. Staged
effects retain source accounting and publish into the destination's queue. The
nonhierarchical path does not allocate the additional routing/target arrays.
Public descriptor layouts are unchanged.

The expanded native event-composition fixture compares a flat source with local
and remote fanout against five output wrappers and three input wrappers. Two
identical input occurrences reach both sinks, with equal normalized committed
keys and causes for zero and positive delays, including reset/repeat. Focused
address/undefined-behavior checks passed for event composition, composition,
runtime, scopes, ingress and hybrid execution. Full suite result follows below.

M4 remains active: whole-event-tree restoration and mixed event/hybrid/numerical
directors still need implementation and evidence. M5–M8 remain required.

Verification: all 30 normal Meson suites, including Python, passed. Generated
CFFI declarations and `git diff --check` passed; six sanitizer suites passed.

## M4 complete registered-event tree scopes

Following `ea13fad`, event composite restoration now derives from child complete
state, staged-effects support and local director checkpointing. Parent scopes
cover all descendant queues and director state. Provisional leaf records stay
hidden in committed views at every level; a new public latest-execution accessor
lets child directors report provisional work without exposing it as committed.
CFFI declarations include that additive function; public layouts are unchanged.

Root boundary receipt routes into a retained leaf ledger and marks the whole
path waiting. Rewind preflights every descendant receipt against enclosing
semantic prefixes before restoring siblings. Ancestor rewind abandons younger
checkpoint scopes without committing them. Local transmission allocation and
receipt knowledge remain outside snapshots. Unsupported provisional crossings
are rejected. No Time Warp or mixed event/numerical-director claim is made.

Native evidence covers pending sibling effects, nested scopes, late root input,
duplicate receipt, insufficient replay boundaries, ancestor recovery, exactly
once accepted records, missing child restoration, partial checkpoint failure,
and cleanup with provisional pending effects/dirty ingress. Six focused suites
passed with address/undefined-behavior sanitizers. M4 still requires compatible
mixed event/hybrid/numerical hierarchy and examples; M5–M8 remain in scope.

Cleanup review also added a three-level numerical composite with both an outer
scope and active trial at destruction. Trial-owned descendant checkpoints now
retire before enclosing scopes, preventing invalidated child tokens from being
released again. Normal and sanitizer composition regressions pass, as do stale
root-epoch rejection and event-tree teardown with late retained input.

Final verification: all 30 Meson suites, including Python, passed after the
cleanup changes. Expanded event-tree rejection tests passed in normal and
sanitizer builds. Generated CFFI declarations and whitespace checks passed.

## M4 delegated hybrid boundary mechanism

Following `7f61ebf`, a native hybrid director can defer exact reactions while
retaining ownership of its continuous advancement and early-event recovery.
New public operations select this mode before progress, inspect it, and
explicitly dispatch the least pending boundary occurrence. Boundary dispatch
may operate exactly at a temporary execution ceiling without rewriting time;
it still requires complete local boundary discovery and rejects the configured
half-open end. Ordinary dispatch cannot bypass delegation. Additive CFFI
functions are generated from installed headers; descriptor layouts are unchanged.

Native hybrid evidence covers registered and hidden 0.3 s events, stopped
pre-event state, unchanged deadlines, three causally ordered same-time
reactions, wrong-tag rejection, reset, half-open end, and restoration/replay
with distinct replacement transmission IDs. Continuous resumption reaches
x=0.7 at 1 s. This is a prerequisite for mixed directors, not completion of the
mixed composite adapter. Trial-effect export/acceptance across those boundaries
and the full M5–M8 deliverables remain required.

Verification: all 30 normal Meson suites passed, including Python. Five focused
sanitizer suites passed; the added delegated-scope replay case then passed in
both normal and sanitizer builds. Generated declarations and whitespace checks
passed.

## M4 hybrid composite binding and native example

Following `c48dd53`, `tempo_hybrid_composite_bind` now connects real child hybrid
directors to parent numerical advancement, discovery and exact reaction
selection. The first mapping profile has exact inputs and mapped output
candidates/event aliases. Child policies retain their numerical method and
step. Parent early-boundary recovery restores complete child scopes. A reached
grant checks every child clock, fixing a test-discovered premature completion
for registered-event-only children. Event dispatch refreshes composite output
candidates without adding wrapper semantic records.

The hybrid suite compares flat/nested committed keys, production tags and causal
references at depths one and three, both registration orders, zero/positive
delays, fixed/iterative/adaptive parent methods, reset, registered and discovered
boundaries, zero-time events and exact input at 0.3 s. The unchanged native
integrator example now runs through three directors with `--nested`, optionally
`--adaptive`; both variants are normal Meson tests. Public API/CFFI changes are
additive; descriptor layouts remain unchanged.

Initial expanded tests failed because queue emptiness allowed a composite to
report a grant before a registered child clock reached it. Requiring actual
child reached times corrected that behavior; all focused checks then passed.
Trial boundary inspection and effect-history views now include descendant
queues. Cross-director continuous-trial exports remain explicitly rejected and
have a no-accepted-effect/restore regression until transactional destination
queues are implemented. Boundary-reaction exports are exercised successfully.
M4 still needs that service, broader sampled boundaries and conservative bounds;
M5–M8 and the full original deliverable remain active.

Verification: the full 32-suite run passed after the registered-clock repair.
Seven focused sanitizer suites passed; final hybrid capability and interval-
export rejection checks also passed in normal and sanitizer builds. The new
composite does not advertise constant sampled-input support. Both nested
example commands printed the expected 0.7 endpoint and 300000000 ns input time.
Generated CFFI declarations and whitespace checks passed.

## M4 transactional interval exports across native directors

Following `6be1fe7`, hierarchy interval effects can reach sibling and ancestor
queues provisionally. Every enclosing source-side trial journals delivery
identity/target, and exact dispatch is prohibited under an open ancestor trial.
Rewind removes only those queued instances, preserving unrelated ingress and
receipt ledgers. Semantic comparison/boundary inspection includes exported
journal records outside the local child tree. This replaces the prior explicit
interval-export rejection; unsupported crossings without a common trial still
fail. No public ABI layout changes are needed.

The expanded hybrid fixture covers two depths, both registration orders,
source/receiver placement in children or at the parent, child fixed-point
iteration, parent fixed/iterative/adaptive methods, and zero/positive delay.
A direct interval emission at 0.3 s survives as exactly one accepted occurrence
with original production/receive tags after rejected trials. Equal-valued
unrelated queued input keeps its identity and executes independently. Separate
checks prohibit a descendant reaction while an ancestor trial is open and
exhaust a delivery journal after partial registration, requiring complete
restoration and zero committed events. Retained journal capacity is included in
state bytes; nonhierarchical runs do not allocate journals.

This is native coordinated numerical rollback, not optimistic LP execution.
Broader sampled boundary mappings and conservative composite bounds remain M4
work. M5–M8 and the original acceptance scope remain active.

The event-history rejection fixture initially had no numerical coupling
variables, so selecting iteration did not cause a retry. It now includes an
explicit internal sampled coupling variable. Deterministic exports pass replay;
a deliberately changing export history fails without consuming the unrelated
input or committing any event. Positive nested-iteration cases use that coupling
as well. Six focused address/undefined-behavior suites pass with this expanded
coverage. Generated declarations and whitespace checks pass.

Final verification for this increment: all 32 normal Meson suites pass (including
Python/CFFI; Python suite 40.49 s). The generated declaration check and
`git diff --check` pass. No external simulator or distributed transport evidence
is claimed by these local hierarchy tests.


## M4 mixed sampled/exact hybrid boundaries

After `de373f2`, `tempo_hybrid_composite_bind_mixed` supplies copied per-map
communication kinds without changing descriptor layouts. It validates connected
and nested kinds and actual child capabilities, propagates constant estimates
through local substeps, and preserves sample provenance. Exact routing/receipt
rejects sampled maps; explicit sample binding rejects exact maps. The existing
all-exact hybrid binding retains its contract. Public headers and generated
CFFI declarations include the additive operation.

Initial tests exposed a boundary-discovery check that confused a numerical
endpoint estimate with an exact future input. Discovery now accepts a constant
estimate covering its current boundary without moving the event timestamp.
The native tests verify the required Jacobi/GS/iterative endpoint tables across
one and three wrappers in both orders, explicit held endpoint estimates, reset,
exact 0.3 s interruption with fixed/adaptive execution, and incompatible kinds
or absent capabilities. Conservative composite bound derivation remains M4 work;
M5–M8 remain required and are not claimed by this change.


The mixed native example adds a held gain of two alongside the exact command,
with fixed and adaptive three-director runs registered in Meson. Its required
endpoint is 1.4 at 1 s, with one input reaction at 0.3 s. A focused negative
case rejects a grant beyond a boundary hold's validity interval and restores
both participants. The first full 32-suite run passed before adding these two
examples; six sanitizer suites passed, with final expanded verification below.

Final verification: all 34 Meson suites pass, including Python (41.20 s) and
both new executable examples. After the final interval-validity check, hybrid
and sampled-composition sanitizer suites pass again. Generated CFFI declarations
and whitespace checks pass. The next hierarchy gap is conservative parent
coordination: its present setup guard still rejects event directors rather than
claiming bounds from only a wrapper clock or an empty local queue.


## M4 conservative registered-event hierarchy

After `c6c7f1b`, a conservative root can delegate registered-event child directors.
Production bounds account for their earliest pending work, including when a
custom bound provider reports no autonomous work. Compiled routes now retain
the modeled connection owner; exports validate its promise and update boundary
coverage only after destination queue registration. Leaf identity and semantic
ordering remain unchanged. Opaque/advancing composite activity bounds report
unknown. No public descriptor layout changes are needed.

The initial expanded fixture selected conservative execution on a plan pinned
to event execution, and setup correctly rejected that mismatch. These reusable
test plans now explicitly select the public `external` policy slot; root and
child policies remain separately selected at runtime. Tests subsequently pass
flat/nested trace comparisons through 64 director levels, positive/zero delays,
identical events, local/export fanout and reset, using a custom registered-work
bound provider. Focused assertions check the initial open production bound,
delayed channel bound and final covered export prefix. A three-director
conservative example is registered in Meson.

Conservative hierarchy with advancing leaves/hybrid children is still rejected
with participant-specific diagnostics. Its bound/grant derivation remains M4
work; M5–M8 and the full assignment remain active.

Verification: all 34 native/example suites pass, including the new nested
conservative command, and six focused address/undefined-behavior suites pass.
The first full run caught stale generated CFFI text after a public-header comment
introduced a blank line. Regeneration changed only that blank line; the Python
suite then passed (40.69 s), along with the declaration and whitespace checks.
The final hybrid focused run also verifies unknown composite activity bounds.

## M5 native framing and reliable-stream foundation

Inspected `26b04fd` with a clean worktree. The M4 local profiles have executable
flat/nested equivalence and original-tag early-event evidence; their explicitly
rejected combinations remain documented. M5 now adds an installed `tempo/wire.h`
and native codec/nonblocking stream implementation. The version-1 envelope uses
explicit big-endian fields, original producer identity/coverage, nonzero epoch
and sequence, bounded payload lengths, and distinct request IDs. Its host
message and peer descriptors use ABI version/structure size; generated CFFI,
Python category enums, and compiler-based field layout checks are updated.

Framing owns copied immutable payloads, partial decodes and queued writes with
explicit transfer/release rules. Bounded IO handles partial reads/writes,
EAGAIN/EINTR, clean half-close, malformed frames and peer failure. There is no
raw C serialization, SIGPIPE termination, silent payload truncation, automatic
reconnect or simulated-time advance based on socket activity.

`test_wire` checks golden bytes, all fragment boundaries, concatenated equal
frames, every required category, malformed/oversize headers, incomplete EOF,
write queue limits, backpressure and descriptor cleanup. A native forked worker
uses loopback TCP with deliberately small IO budgets for a request/grant/reached
exchange. Both normal and address/undefined-behavior builds pass this test.
This is a framing test, not a claimed simulator/coordinator run. Only one host
was tested. Native workers executing participant grants, message payload schemas,
root/child broker routing, epoch/request/coverage run validation and distributed
conservative acceptance remain M5 work. M6–M8 remain active as well.

Transport documentation now specifies the wire bytes, ownership, limits and
actual evidence. The roadmap distinguishes historical Python-driven FastDyn
demonstrations from the required native FastDyn-owned adapter; none of those
historical results is substituted for M7 evidence.

Final verification: all 36 Meson suites pass, including the Python ABI/layout
and wire binding checks (Python suite 40.96 s). The wire sanitizer suite,
generated declaration check and whitespace check pass. No broker topology or
distributed scheduler support is claimed by this increment.

## M5 explicit conservative payload records

Inspected `734f52c` with a clean worktree. Added installed
`tempo/wire_records.h` and native schemas for requests, grants, reached records,
bounds, capabilities and exact events. All fields are written individually in
network byte order; shared private byte helpers serve envelope and payload
encoding. Request IDs remain in the envelope. Exact records retain model IDs,
semantic key, cause, production/receive tags, instance and original effect
sequence independently of worker routing and frame stream identity.

Validation rejects wrong lengths/types, nonfinite numeric payloads, invalid
phases/tags, unknown flags, inconsistent epochs/request IDs, self/future covered
prefixes, and provisional grants/events. Unknown and infinite bounds have
distinct canonical representations. Byte views borrow decoded frames; packing
copies their bytes. Generated CFFI and a native binding test exercise the new
operations. No public existing descriptor layout changes are needed.

The public-library `wire_records` suite checks byte-fragmented records, original
times/microsteps, open/closed bounds, capabilities, integer extremes, IEEE float
bits (including negative zero), byte payloads and malformed input. The real
loopback TCP/process fixture now uses these schemas with request 42: desired
10 ms, allowed 8 ms, reached 7.3 ms and an early-event stop reason. This verifies
wire fidelity, not simulator execution or a safe-grant decision. Both wire
suites pass normally and under address/undefined-behavior sanitizers.

Full registration/initialization and batch payloads, native worker execution,
broker topology and coordinator epoch/request/coverage state validation remain
M5 work. M6–M8 and the full original assignment remain active.

Final verification: all 37 Meson suites pass, including Python/CFFI (40.75 s).
Both transport sanitizer suites, generated declaration consistency and whitespace
checks pass. This increment does not enable distributed execution in configuration.

## M5 native forwarding broker hierarchy

Inspected `517bba5` with a clean worktree. Added installed `tempo/broker.h`
with opaque broker ownership, versioned configuration, compiled destination
routes and bounded fair progress. It forwards immutable existing wire frames,
never chooses a policy/grant, requires upstream worker effects to traverse the
authority, preserves original metadata, and checks subtree/source ownership.
Stale epochs are counted/dropped; future epochs and invalid routes fail. Queue
backpressure retains one frame per input peer; permanently oversized forwarding
fails instead of waiting forever. Explicit authority shutdown drains output;
unexpected EOF is a named run failure.

The public-library broker test forks a root, two child brokers and two worker
protocol fixtures, connected by real loopback TCP. It compares the same traffic
with a single root: four separate same-valued event records retain identity,
tags, semantic keys and payloads. Small byte budgets, deterministic host delays
and bounded queues exercise fragmentation/backpressure. Duplicate requests,
stale epochs, ordered effect/REACHED traffic, authority-routed effects and
shutdown/reaping are checked. Additional local failures cover worker EOF,
future epoch, unknown destination, authority bypass, an impossible queue limit
and a spoofed origin. The API/CFFI layouts and Python role enum are updated.

This is working broker transport with native protocol fixtures. It is not yet
the reusable worker adapter execution loop or a coordinator making safe grants
from live participant bounds. Those state machines, full initialization/batch
schemas and distributed conservative equivalence remain M5 work. No multi-host
or distributed Time Warp support is claimed; M6–M8 remain active.

Final verification: all 38 Meson suites pass (Python ABI/binding suite 40.77 s).
Broker and both wire suites pass with address/undefined-behavior sanitizers;
generated declaration and whitespace checks pass. The test waits/reaps each
forked broker/worker; a post-run process check finds no remaining test brokers.

### M5 increment: request completion and effect receipt ledger

Inspected revision `b0b0c7c`; preserved the existing broker implementation.
Added public `request_ledger.h` and `src/transport/request_ledger.c`, installed
header/library exports and generated CFFI declarations/layout coverage. The
per-worker authority ledger records desired/granted/reached boundaries and
checks request IDs, epochs, original stream order and actual production tags.
It reuses `tempo_stream_t` for receipt coverage rather than maintaining another
simulation clock. Effects are prepared/copied before routing and acknowledged
only after registration. A completion arriving ahead of its covered data stays
pending. Exact duplicate receipts are idempotent; conflicting duplicates,
overshoot and completion preceding an effect fail with worker/request context.

The public-library test exercises requested 10 ms / granted 8 ms / reached
7.3 ms, two delayed effects, duplicate registration, stale completion after a
new request, epoch reset, explicit transport retirement, premature request
prefixes and bounded receipt exhaustion. The latter never discards required
receipts or advances the prefix to escape a resource limit. Retired frame copies
are freed only on an explicit caller retirement proof; current correlation and
production/sequence limits remain outside reclaimed frame storage.

This ledger is an operation-stream protocol service, not a completed worker or
safe-grant scheduler. Its initial accepted categories are TIME_REQUEST, EVENT
and REACHED with an admitted stream starting at sequence 1. Full session
admission/control integration, native participant execution and authoritative
conservative grant selection across workers remain M5 work. M6–M8 remain active.

Verification: all 39 Meson suites pass (Python suite 41.21 s). The ledger,
wire, typed-record and broker suites also pass in the address/undefined-behavior
sanitizer build. Generated CFFI declarations and whitespace checks pass. No test
broker or worker remains after the process tests.

### M5 increment: native leaf execution outside the scheduler

Started from `585562c`, with a clean worktree. Separated the opaque adapter host
service dispatch from the local-runtime implementation without changing the
public adapter context layout. Added `worker.h` and `src/transport/worker.c`:
a native leaf executor using the same adapter initialize/event/advance/bound
callbacks. It receives already authorized grants, validates actual results and
retains copied emission/timer operations until acknowledged after registration
or transport ownership. No worker-generated safe grants or private scheduler
were added. Candidate effects from failed callbacks are inaccessible, including
when the adapter ignores an emission error. The executor owns local slots and
payloads, bounds retained effects, and destroys an owned adapter at most once.

The public-library worker test executes the same source/integrator descriptor
directly and through a test bridge under the existing conservative policy. All
three required delays in both registration orders preserve delivery tags and
integrals. Additional tests exercise equal byte occurrences, initialization
timers, copied stack payloads, acknowledgement gating, overshoot, incompatible
grants, ignored callback errors, invalid ordering and failed initialization
cleanup. Installed headers, generated CFFI and field-layout tests are updated.

This is working native adapter execution, not yet the full wire session or a
process-based conservative reference run. Socket dispatch/admission and the
reusable authoritative coordinator remain M5 work. Numerical/periodic/composite
worker profiles, distributed restoration/optimism and session reset are not
advertised. M6–M8 remain active. See transport/README.md for exact ownership and
capability boundaries.

Verification: all 40 Meson suites pass (Python suite 40.73 s). ASan/UBSan passes
for worker, runtime, coordination, numerical, periodic, hybrid, sampled composite
and event composite suites. After allowing the adapter's optional destroy hook
and adding the Python effect enum, worker tests pass again in both builds and
all seven Python ABI/binding tests pass. Generated declaration and whitespace
checks pass. No external simulator or distributed execution claim is based on
these local executor tests.

### M5 increment: worker output batches and completion coverage

Inspected clean revision `f2da251`. Added public `worker_wire.h` with a bounded,
explicit big-endian OUTPUT_BATCH schema for captured EMIT/TIMER operations.
It preserves operation order, equal payload occurrences and original tags,
leaving modeled routing and identity assignment to the authority exactly once.
Decoder validation covers the whole batch before exposing indexed borrowed
views. Empty batches are valid; malformed tails, missing/oversize payloads,
invalid kinds/tags and nonfinite scalars fail. Shared scalar helpers keep EVENT
and OUTPUT_BATCH validation consistent rather than duplicating their codecs.

Extended the request ledger to retain/prepare worker batches and validate every
production tag against the issued grant and reported reached time. Receipt
coverage advances only after the caller registers all operations. Tests hold
REACHED ahead of the batch, retain views after caller-frame destruction, and
check that the completion remains pending until registration. Native worker
source/integrator tests now pass their effects through the actual batch codec
before the authority bridge routes them. This remains a local test bridge,
not a completed native process coordinator; M5 session/admission integration
and M6–M8 remain active.

Verification: all 41 Meson suites pass (Python 40.57 s). Worker, worker-wire,
EVENT/control codecs and request-ledger suites pass under ASan/UBSan. Final
focused reruns in both builds also pass after adding duplicate-batch and invalid
last-production coverage checks. Golden-byte and one-byte fragmentation tests
verify the specified representation independently of encode/decode round trips.
Generated CFFI declarations and whitespace checks pass.

### M5 increment: native worker stream sessions

Inspected clean `a8bf873`. Added `worker_session.h` and a bounded native session
state machine around the executor/stream peer. It performs registration,
provisioned-run initialization, actual capability reporting, timestamped event
callbacks, worker time requests and correlated grants. Captured effects and
intrinsic bound reports precede READY/REACHED; native actual reached times are
preserved. Explicit shutdown drains its reply; unsupported commands and protocol
violations never become successful model completion. Deduplication stores exact
command receipts under explicit limits; duplicate commands do not invoke the
adapter again. Future epochs, bad origin/authority, stale grants, incompatible
initialization and conflicting duplicates are errors. Session ownership covers
worker/peer cleanup, not process reaping or remote plan construction.

The public-library process test uses a real native adapter in a forked worker
and loopback TCP with 3/5-byte IO budgets. It exercises timers and exact input
reactions, duplicate commands, a 10 ms request / 8 ms grant / actual 7.3 ms early
return, subsequent finish, shutdown and child destruction. Negative runs cover
conflicting duplicate initialization, stale grant IDs, receipt exhaustion and
an adapter process exiting during advance. All children are reaped. The first
negative-test run exposed a test-driver assumption that writes must keep working
after peer failure: an outstanding duplicate could fail before the diagnostic
was read. The resource test now sends one command (its intended limit case),
and the process-death test accepts either named IO failure or EOF. Neither is
accepted as completed simulation work.

Installed headers, generated CFFI and layout checks include the new descriptor
and worker inspection operations. This session is not an authoritative grant
algorithm. The reusable multi-worker coordinator, full session integration with
coverage/compiled routing, and native simulator equivalence through hierarchical
brokers remain M5 work. M6–M8 remain required and active.

Verification: all 42 Meson suites pass (Python 42.18 s). Worker session, executor,
output codec, request ledger and broker suites pass in the ASan/UBSan build.
After making diagnostic truncation explicit, the session test passes again in
both builds (0.23/0.25 s). Generated CFFI and whitespace checks pass; a post-run
process inventory finds no remaining worker-session or broker test processes.

### M5 increment: authoritative native process coordination

Inspected clean `6758ac31f1b0f506431f4747bf93f25e37cf4dda` before this increment.
The existing worker/session tests passed before adding the public process bridge.
`tempo/process.h` and `src/transport/process.c` now bind remote leaves through
public runtime adapter/grant/routing operations. The coordinator owns the shared
plan, clock acceptance and pending effects; forwarding brokers choose no grants.
Native waits pump all workers with finite wall-clock failure deadlines. Wire and
runtime request IDs are correlated separately. Effect registration precedes
bound/completion visibility, and the ledger accepts an advance only after the
outer runtime accepts its actual result. Failed initialization/binding remains
terminal and cleanup releases each successful binding once.

Worker session profile 2 adds explicit VALUE records to OUTPUT_BATCH, one per
candidate output slot at the actual reached boundary. These records do not emit
modeled events. EMIT/TIMER preserve occurrence semantics. Old profile 1 is
rejected during admission. Headers, installed lists, CFFI declarations, Python
effect enum and layout checks changed together. The existing epoch getter moves
to runtime.h; a new setter permits selecting an epoch only before work exists.
No existing runtime field is silently reinterpreted. Ownership and limits are
specified in the public headers and transport documentation.

`tests/test_process.c` uses real native adapter callbacks in two forked workers,
with either one root broker or a root plus two child brokers. It shares the
source/integrator fixture with the local worker test. All three modeled delays
and both participant registration orders give the required delivery times and
integrals, and normalized committed events match the in-process reference.
A separate registered-event adapter runs unchanged under event and conservative
policies through both broker topologies: identical events react separately and
candidate snapshots create no extra events. Fresh epochs recreate model state
and reject old-epoch traffic. A worker exiting during advance produces a named
failure; all processes are reaped. IO budgets of 3–11 bytes and deterministic
broker pauses exercise fragmentation/delay. Deployment tested: loopback TCP on
one Linux host, not two hosts.

Development failures were retained as diagnostics while correcting their causes:
initially a duplicate epoch getter conflicted with the already implemented
composition getter (the existing implementation is now reused); the new event
fixture initially compiled a conservative plan (corrected explicit selection);
and event shutdown exposed the conservative-only runtime completion query.
The query now recognizes policy-reported completion, while unfinished
nonconservative policies return WAITING. Existing event/conservative work is not
changed to hide the shutdown failure.

In-place remote reset, remote composites/numerical trials and distributed
optimism remain rejected. Plan provisioning and process ownership are explicit
application responsibilities; deployment TOML/CLI and multi-host measurements
remain delivery work. M6 Time Warp, M7 real FMI/FastDyn evidence, and M8 complete
configuration/extensibility/measurement delivery remain required and unfinished.

Validation for this increment: `.venv/bin/meson test -C build --print-errorlogs`
passed 43/43 registered tests (Python 41.68 s, process integration 12.60 s).
`.venv/bin/meson test -C /tmp/tempo-v2-asan process worker_session worker_wire
worker request_ledger runtime coordination --print-errorlogs` passed 7/7 with
address/undefined sanitizers (process integration 12.71 s). Generated CFFI
`--check` and `git diff --check` passed. No test worker/broker processes remained.
These timings describe test execution, not the final performance benchmark.

### M6 increment: public LP execution and history service

Inspected clean `f94f8df` after the verified M5 process bridge. The next required
work is optimistic event execution, with participant checkpoints distinct from
receipt/cancellation knowledge. Added installed `tempo/speculation.h` and native
`src/state/speculation.c`, reusing ordinary event reaction, effect generation,
identity, payload and checkpoint mechanisms. No history is allocated for other
policies. New versioned configuration and execution-state enum are mirrored in
CFFI/Python and the layout test.

Opaque execution tokens retain a pre-event checkpoint, input and emitted
transmission records. LP suffix rollback restores model/slots/logical counters,
retains newly acquired input knowledge outside snapshots, and leaves unrelated
LPs untouched. Explicit policy-proven frontier commitment merges records in
semantic order and retains the earliest uncommitted base checkpoint. Limits,
reset and destruction release owned state without forcing commitment. Normal
reactor diagnostics and simulator-independent capability checks remain in place.

`test_speculation` drives a provisional 1/1/2 cascade and corrected 11/11/22
replay through public services. It checks sink visibility, prefix reclamation
followed by rollback, full-key equal-tag ordering, fresh replacement IDs,
record/memory limits, malformed input, end exclusion, reset and trace parity.
The first new fixture failed binding because it omitted its required resolution;
that fixture was corrected to resolution=1, without weakening capability checks.

This is an M6 mechanism increment, NOT a completed Time Warp policy. Test code
currently supplies cancellation delivery and safe frontiers explicitly. The
automatic multi-LP dispatcher, positive/negative ledgers, anti-before-positive,
duplicate retirement, in-flight GVT computation and speculation throttling
remain required. Provisional model assertions also need an explicit result
contract distinct from fatal callback errors. M7/M8 and the entire assignment
remain active. See `docs/speculation.md` for exact ownership and scope.

Validation: `.venv/bin/meson test -C build --print-errorlogs` passed 44/44
registered tests (Python 47.69 s). `.venv/bin/meson test -C /tmp/tempo-v2-asan
speculation runtime coordination numerical scopes process --print-errorlogs`
passed 6/6 with address/undefined sanitizers. CFFI generation `--check` and
`git diff --check` passed. These are correctness checks, not final performance
measurements or a claim that all M6 acceptance tests exist.

### M6 increment: automatic local Time Warp policy

Inspected clean `e8797f9`. Added `tempo/timewarp.h` and a public-header-only native
policy in `src/policies/timewarp.c`, selected explicitly as `time_warp`. It uses
the existing provisional execution service. Initial work and emitted messages
enter runtime-owned local transport frames; each event participant is an LP.
Receipts, cancellation knowledge and copy counts survive LP rollback. Aggressive
anti-messages travel through queues, not recursive adapter calls. Held and
pending positives/negatives constrain GVT between atomic operations. Committed
records are globally merged by semantic key, and receipt retirement requires
GVT plus zero outstanding copies in the closed local transport.

Native tests reuse the same cascade adapter under the event reference, manual
history service and automatic Time Warp. They exercise the actual 1/1/2 then
11/11/22 cascade, anti-before-positive, duplicate frames, delayed negatives versus
replacement sends, held-message GVT, prefix retirement followed by rollback,
equal-tag semantic-order stragglers, dispatch/delivery orders, lead throttling,
resource failures, end exclusion, trace parity and reset. The prefix test first
mistook D's still-provisional old value during cancellation propagation for the
whole old chain; it now checks all three provisional values before asserting the
pre-straggler frontier. No runtime behavior was altered to satisfy that assertion.

`examples/native_timewarp.c` supplies runnable native cascade/reference modes.
Observed duplicate case: B=11,C=11,D=22, sink 22 once at 12000000 ns, three
rollbacks, two cancellations. Anti-first case: one rollback/one cancellation,
one positive suppressed before delivery. Neither transport control changes a
modeled timestamp. Public headers, installation lists, CFFI and layout checks
include the new configuration, delay rules and statistics types.

See `docs/timewarp.md` for exact GVT assumptions, retirement proof and budgets.
M6 still requires provisional assertion/result handling and completion review of
remaining timer/frontier paths. The high-level TOML/Python runner, M7 real native
adapters and M8 final delivery remain required. Distributed Time Warp is rejected;
no multiprocess commitment protocol or mixed speculative boundary is claimed.

Validation: the first full run exposed two historical unknown-policy tests using
`time_warp`; they now use `unknown_policy`, and a separate Python test verifies
that the legacy runner rejects native Time Warp rather than substituting a
scheduler. A missing exception import in that new test was corrected. The full
`.venv/bin/meson test -C build --print-errorlogs` then passed 48/48 (Python
40.69 s). The final fair alternate-delivery/diagnostic-statistics adjustment
passed all five targeted policy/service/example tests in both normal and
address/undefined sanitizer builds. All seven Python runtime-layout checks passed
after regenerating CFFI. `git diff --check` passed. Test timings are not final
performance measurements.

### M6 increment: provisional model outcomes

Inspected clean `c349989`. Added explicit `MODEL_RESULTS`, native reporting and
owned result records. Model assertions are no longer forced to masquerade as
infrastructure callback errors. The event policy commits reports at its safe
reaction boundary; Time Warp stores them with the event checkpoint, suspends
that LP and discards reports on rollback. A committed assertion terminates the
semantic prefix at its full event key, without exposing later speculative work.
FINISHED closes an LP only at commitment; earlier input/cancellation can undo its
provisional terminal state. Relevant post-finish input is diagnosed, not dropped.

`results` tests use the same native adapter under event and Time Warp policies.
They demonstrate false-assertion recovery, provisional FINISHED replay, a genuine
assertion under both policies, exclusion of future committed output, fatal IO
failure despite an earlier report, ignored report errors, duplicate/oversize
reports, emission after reporting, copied text lifetime, reset, trace parity and
unsupported-policy rejection. Negative callback returns remain immediate errors.

The additive API is installed in `tempo/results.h` with reporting in adapter.h;
context/adapter layouts are unchanged. New capability bit, record, report kinds
and diagnostic observation kinds are mirrored in CFFI/Python and layout/enum
checks. Worker transport explicitly rejects MODEL_RESULTS instead of sending
unversioned result bytes or silently dropping reports. Other director/result
combinations remain rejected. A first compile exposed a missing public include
in the event policy; it was corrected before final validation.

M6 timer/frontier acceptance review, M7 real FMI/FastDyn evidence, M8 complete
configuration/external policy/measurement delivery, and all original assignment
requirements remain active. See `docs/results.md` for the exact report, terminal
input, publication, ownership and failure contracts.

Validation: the full normal suite passed 49/49, followed by seven focused
address/undefined sanitizer tests. The final copied-text, size-overflow and
unsupported-policy checks passed in both builds. After adding explicit rejection
of speculative/model-result composite children, all four affected tests
(`results`, `timewarp`, `event_composition`, `composition`) passed in both builds.
This rejects the unsupported commitment boundary during binding, before child
execution. CFFI generation and whitespace checks passed.

### M6 increment: generated timers and frontier audit

Starting at `edffe56`, extended the optimistic acceptance fixture with a timer
created by provisional work. Normal, anti-before-positive and delayed-cancellation
runs (with duplicate frames) undo that timer and its downstream chain, preserve
new input and replay exactly one replacement timer. Their five committed records
match the unchanged event reference. The first test draft incorrectly assumed an
old downstream value could exist only before rollback; delayed cancellation can
retain that value while unrelated earlier work commits. The assertion now checks
the initial provisional chain before cancellation begins; final semantic equality
and exact-once timer checks are unchanged.

The public cancellation observation service previously left frontier validation
entirely to the policy. It now rejects newly applied cancellations below GVT,
with identity, tag and frontier, before changing counters. Added positive and
negative tests below `(5,1)` at `(5,0)` after prefix checkpoint reclamation; both
fail without changing committed output/model state. The built-in positive-arrival
error now also reports identity and both tags. Three affected native tests passed
in normal and address/undefined sanitizer builds. No distributed/mixed commitment
support is implied. M7 and M8 remain outstanding.

### M7 increment: native FMI scalar profile

Starting from `3e494ef`, added optional `libtempo_fmi`, with unmodified official
FMI v3.0.2 headers/license, libxml2 metadata parsing, host-binary loading through
typed function pointers, initialization and bounded discrete iteration, positive
DoStep, checked actual lastSuccessfulTime, sampled Float64 input/output and
opaque FMU state ownership. Native hybrid execution defers internal transitions
to their original event boundary and restores/replays interval trials. No FMI
branch was added to generic scheduling. Unsupported scalar profiles, missing
state, time resolution/overshoot and missing declared symbols are diagnosed.

Added a reproducibly built native FMU with checked FMI states and the independent
equation x'=u+mode, mode changing at 0.3 s. Normal and short-with-earlyReturn-false
runs reach 1 s with x=0.7, one boundary event and real state trials. Negative cases
exercise overshoot, absent state support and unsupported arrays. Address/undefined
sanitizers passed this fixture. The first full run passed all 49 native/example
entries but found the optional config missing from the umbrella header in the
Python ABI test; the header was added and the full suite rerun.

Built Reference-FMUs v0.0.39 commit
`c8d4e6d90fa14be49d7622badf30e38eebea5e0a`, unmodified, with GCC 9.5.0/CMake,
FMI_VERSION=3, MODEL_NAMES=Dahlquist. Actual reached time was 1000000000 ns;
output 0.34867844009999999 agrees with that FMU's ten explicit Euler steps.
The same run passed as the registered `fmi_reference` integration test. Exact
commands, paths, source/header hashes and limitations are in the adapter README.
The optional header/config and CFFI layout are additive; no core dependency on
libxml2, FMI or FastDyn is introduced. Core can disable the optional adapter.

M7 is not complete: native FastDyn-owned integration/live budget retargeting
and remaining adapter-profile evidence are still required. Inspected clean
`/data/fastdyn` at `dd2205ca74d04f9de52aa25f97e23651fa279a24`; no FastDyn files
have been modified in this increment. M8 high-level configuration, external
policy example, acceptance/support matrix and measurements also remain active.

Final validation: full normal suite passed 51/51 including Python (40.95 s) and
the reference integration. Subsequently the native reference runner added
conservative and explicit checkpoint/step/restore/replay probes. The disabled-FMI
build configured without resolving libxml2 and passed causality/runtime/Time Warp
3/3. CFFI generation and whitespace checks passed. Sanitizer FMI fixture passed
1/1. These are correctness runs, not final performance measurements.
All three final external-reference tests passed: numerical, conservative and
explicit replay, using the same adapter implementation and unmodified FMU.


### M7 increment: FastDyn-owned native control

Starting from Tempo `8cc5778`, built and tested the optional native adapter in
FastDyn, preserving dependency direction. Delivery patches, exact bases and
observed timings are in [the integration record](../integrations/fastdyn/README.md).
The native loop checks real current time, requires exact-stop support, replaces
remaining budget with an absolute deadline, waits for STOP and validates actual
reached time. An early STOP is an exact occurrence, not a changed scalar sample.
No generic Tempo policy branches on FastDyn or QEMU. The SDK was installed from
Tempo and used without private headers.

Real firmware reached all twelve grants exactly. A positive early stop at
4803168 ns was retargeted from 60000000000 ns to 5303168 ns and reached the latter.
The deterministic transport fixture checks the 300000 ns event and following
microstep. Native/sanitizer tests passed 12/12; configured FastDyn units passed
364 with 21 skipped; its existing minimal workload passed. Missing catalog/header
prerequisites were recorded before installation, without changing unrelated tests.
The source-only conservative profile rejects unsupported inputs/restoration.
High-level configuration parity, installed external-policy evidence, acceptance
matrix audit and final measurements remain active M8 work.

### M8 increment: installed external policy

Added `examples/external_policy`, a physical-time-slice director built outside
`src/` against staged installed headers and the public shared library. It uses
public event dispatch/requirements/results operations and yields at a new physical
time or its work budget. Existing native event participants are unchanged; only
the example's policy selection is configurable at compilation. Two identical
events arrive at `(3,1)` in flat, nested and conservative-parent runs. The normal
Meson runner registers this install/compile/run check. Its first invocation found
a test-harness compiler-wrapper handling error (`ccache` was passed alone); the
harness now forwards the full compiler command, and the installed test passes.
No private include path or internal library is linked. Configuration parity and
final acceptance/performance evidence remain open.

### M8 increment: local V2 configuration and reusable native models

Added public reference-model construction with complete model checkpoint ownership
and no hidden work. Python dictionaries and `[runtime]` TOML select native event,
conservative, numerical, algebraic, periodic, hybrid and local optimistic policies.
Exact and sampled ports/delays are explicit; capability mismatches fail before
forward work. Native callbacks, not Python, execute every reaction and interval.
CLI explain reports actual capabilities; V2 JSON trace separates diagnostics from
normalized committed records. Legacy configuration remains supported separately.

End-to-end tests check both host orders and numerical tables, fixed-point/algebraic
solutions, hybrid x=0.7, multiple rates, step-doubling refinement, identical/end
boundary events, actual optimistic rollback with committed-reference equality,
reset and tracing. The first test exposed a Python symbol spelling mismatch
(time_warp vs timewarp); corrected the lookup without changing native behavior.
The complete pre-increment suite passed 54/54. Final checks for this increment are
recorded below. Nested/multiple-region, process and real-adapter TOML declarations
remain outstanding and are explicitly rejected by this local profile. Final
support matrix, audit and measurement delivery also remain active.

Final validation for this increment: the normal Meson suite passed 54/54,
including 109 Python tests. The 23 V2 configuration/CLI/example tests also passed
with the address/undefined-instrumented library (Python host leak detection was
disabled; address/undefined checks remained enabled). CFFI generated declaration
and full-field ABI checks passed. `--explain` and optimistic `--stats` were run
through the public CLI. No performance claim is made from these correctness runs.


### M8 increment: recursive director configuration and hybrid port ownership

Composite declarations now compile nested local directors through the public
sampled/event/hybrid bind APIs, retaining child plan/configuration lifetimes after
runtime ownership transfers. Explicit boundary maps/kinds preserve tags and
identity; no flattening occurs. Ten-level registered-event nesting matches flat
committed records and reset; a child Jacobi director with 0.25 s steps runs inside
a Gauss–Seidel parent using 0.5 s grants. The nested hybrid example preserves its
0.3 s input and final x=0.7 while an independent root event produces z=1.2.

The unequal-port hybrid case exposed a native heap-buffer overread: readiness
looked up a child leaf's destination port in the enclosing plan. It now checks
parent boundary readiness without interpreting descendant-local IDs, then lets
the child validate its local input on delegated dispatch. Also removed a misplaced
descendant-selection early return from local queue validation that could skip
enabling hybrid mode when earlier child work coexisted with queued parent work.
The new test exercises both conditions. The first incompatible-composite test
incorrectly expected an independent numerical child under conservative grants to
be rejected; changed it to the actual unsupported registered-event parent. No
valid combination was disabled to satisfy that test.

Process deployment and real-adapter configuration, final acceptance audit/support
matrix and performance delivery remain active. Periodic/optimistic composite
boundaries remain explicitly rejected where the native profile cannot support them.

Validation: the 27 configuration tests then present passed against the
address/undefined-instrumented library; after adding the runnable nested TOML
case, all 28 configuration tests passed normally. Existing hybrid/composition
native tests passed 5/5. Full Meson suite passed 54/54, including the expanded
Python suite. The original failing unequal-port case produced an ASan heap-buffer
overread at hybrid.c:51 before the ownership fix; it now passes with the same
mapped ports and timestamps. CFFI/ABI and external installed-policy tests remain
in the full suite.


### M8 increment: optional native FMI configuration

`fmi3` declarations now open the optional native adapter, ask it to add its XML
ports, and bind its actual descriptor through the existing public runtime.
All model transitions remain native. File-relative FMU paths, explicit replay
assurance and checkpoint/time-resolution settings are supported; private boundary
ports cannot be used as configured input. Exact trace payloads now decode by
their declared type (including FMI's INT64 internal boundary), instead of assuming
all configured participants emit Float64 events. Instance ownership transfers
only after successful binding, with cleanup for partial spec/plan failure.

The reproducible FMU runs through Python/TOML with ordinary and short-return
behavior, actual 1 s reach/x=0.7, a 0.3 s internal event, and a nested hybrid
director. Missing complete state/assurance and unsupported arrays fail setup;
overshoot reports the native adapter's observed-time diagnostic. Reset remains
an explicit unavailable capability. Process deployment and FastDyn-owned plugin
configuration, final acceptance/support audit and measurements remain active.

Validation: five optional FMI configuration tests passed with the
address/undefined-instrumented adapter/core (Python host leak detection disabled),
and the full normal suite passed 54/54. The unchanged externally maintained
Dahlquist integration tests remain registered and passing. No FMU reset or
restoration capability was inferred by the configuration layer.


### M8 increment: configured native workers and broker trees

Added native blocking worker/broker convenience entry points with bounded
progress and wall-clock idle failure timeouts. Configuration launches/reaps Python
setup processes, but each endpoint enters one native loop; no Python executes per
message/event/grant. The parent uses the existing authoritative process bridge,
not a new clock owner. Explicit broker trees and participant placement compile to
routing tables; a private manifest contains setup data only. TCP stream framing,
sequence coverage, grants and effects remain the existing native protocol.

Root-only and root-plus-two-child-broker configurations match the local event
trace despite seven-byte IO budgets. The remote integrator's no-event intrinsic
bound is explicit and justified by its model implementation; it consumes a 0.3 s
input and reaches x=0.7 at 1 s. A killed worker fails with endpoint/operation
information and all children are reaped. Setup-only explain also cleans up.
Native worker validation had rejected an adapter merely offering optional
PERIODIC capability; it now projects that operation away while rejecting required
period/phase. A focused native test checks both cases and real event execution.
The first setup test also caught a Python helper argument collision, fixed by
naming its type parameter separately from public descriptor name fields.

This configured transport profile covers reference leaf event/conservative work
on loopback TCP. Distributed Time Warp, numerical/process and remote composite
profiles remain rejected. Two-host evidence, FastDyn-owned plugin configuration,
final acceptance/support audit and measurement delivery remain outstanding.

Validation: full normal suite passed 54/54; all seven process-configuration tests
passed with address/undefined instrumentation in authority and spawned endpoints
(Python leak detection disabled). The final watchdog review makes successful
native work reset the idle clock before testing inactivity. After that adjustment,
worker/session/broker/process native tests passed 4/4 and all seven configuration
tests passed again. No endpoint remained after normal/failure/setup-only checks.
CFFI declaration and whitespace checks passed. These are correctness checks, not
performance measurements; transport statistics count broker hops explicitly.

### M8 increment: setup-only downstream native adapter registration

Added `tempo.native` registration, immutable typed port declarations and explicit
unbound/bound instance ownership. Selected plugin modules configure native
instances once; generic policies still see only public descriptors/capabilities.
Factories cannot replace built-ins. Configured event payloads now honor declared
BOOL/INT64/Float32/Float64/bytes types and range checks. The semantic JSON view
includes port IDs and normalized causal parents. Nested relative adapter paths
retain the original configuration directory rather than a diagnostic label.

A public factory runs unchanged native reference participants under hybrid
execution/reset with one creation and no per-step Python callback; invalid ABI
binding releases its unbound native instance exactly once. FastDyn implements
its plugin in its own repository using this interface. The live configured
firmware run observed twelve exact deadlines from 500000 to 6000000 ns; its
native C grant/STOP/query loop is unchanged. Additional protocol/configuration
cases preserve a 300000 ns early return and reject missing/inexact/overshooting
contracts. The setup-only launcher uses FastDyn's public run_config and reaps
its guest group. Final support/acceptance audit and performance delivery remain
active.


Validation: Tempo full suite passed 54/54; ten registration/FMI configuration
checks passed with the address/undefined-instrumented library. Focused tests also
passed after freezing port maps and refining setup validation. FastDyn's full
suite passed 369 with 21 skipped; all 17 native/plugin cases passed normally and
under address/undefined sanitizers. Its plugin commit is `fd93393`, delivered as
the third patch in integrations/fastdyn. Live configured output/diagnostic JSON
are retained there. Guest teardown was verified after the configuration smoke.


## M8 delivery audit and acceptance launcher

The current test-to-requirement map is `docs/acceptance.md`; the profile and
rejection matrix is `docs/support_matrix.md`. Removed obsolete “API only”,
“one policy”, unwired-FMI and unfinished-process statements from current docs.
Historical milestones remain identified as history. `scripts/acceptance.py`
builds a separate directory, runs the normal suite and can include external FMI
and downstream FastDyn jobs. It selects Meson from its own Python environment
and verifies that Meson actually registered the Python aggregate. An initial
launcher check selected system Meson/Python and skipped that aggregate; this
was recorded as 53 native/example tests, not accepted as full acceptance.
The corrected fresh `/tmp/tempo-delivery-clean` build used Meson 1.12.0,
GCC 9.5.0, C11 debugoptimized and Python 3.12.3: 54/54 passed, including the
external Reference-FMUs ordinary/replay/conservative cases and installed policy.

Address/undefined sanitizer validation: 22 native V2 mechanism/policy/adapter
executables passed with leak detection enabled; 45 Python configuration,
process, nested, FMI and downstream-factory cases passed (Python host leak
detection disabled). FastDyn `7f6d240` full units: 370 passed, 21 skipped;
18 native protocol/plugin/probe cases passed. The fourth downstream patch adds
an identical-deadline native budget baseline for measurements; it changes no
adapter scheduling contract. Performance scripts record input/library hashes,
repetitions, ranges, counters and fidelity. Python configures each run and calls
the native runtime once; it never implements the grant/event loop.


The independent clean core-only build `/tmp/tempo-delivery-core` used
`-Dfmi=disabled` and passed all 50 registered tests. Its Python aggregate skips
only the six optional FMI cases; Tempo core has no QEMU/FastDyn dependencies.
No active guest/worker from the Tempo launchers remained after validation.


Final measurements use Tempo core hash
`6d292d22678f3c7955abbf7b9cd1e7827da3a69bf90c650ab5cf096b84569b15`
in both the runtime runner and native firmware probe. Final FastDyn
`a6a21d6` moves baseline formatting outside timing; its fifth delivery patch
is included. An early firmware measurement accidentally used the installed SDK's
library through native RPATH; that exploratory data was excluded. The final
script explicitly selects the measured build via LD_LIBRARY_PATH and records
its hash. Five repetitions plus warmup: firmware direct-budget median 9.314 ms,
Tempo median 9.826 ms (5.5% slower), with overlapping ranges. No speedup or
sub-5% guarantee is claimed. The 0.05 s external Dahlquist experiment failed
because actual short progress was incompatible with the selected numerical
profile; its configuration/diagnostic is retained, not reported as success.
All numerical decreasing-step sequences reduce continuous endpoint error;
convergence residuals are reported as a separate property. The benchmark
rollback workload requires nonzero rollback; diagnostic drops are explicit.

The final combined command in `validation/acceptance-with-adapters.txt` passed
54 Tempo tests, 18 downstream native/plugin tests, and the actual patched-QEMU
firmware probe with all twelve reached deadlines correct. `validation/` retains
the clean core-only, sanitizer and downstream unit outputs. The final support
matrix distinguishes local profiles, hierarchy, restoration and process support;
distributed Time Warp and unsupported mixed/numerical transport remain explicit
rejections. All M0–M8 families now have executable reference evidence; the
T01–T35 map points to their tests and separate real-adapter jobs. Two-host
measurements were unavailable, and no hardware-cycle timing claim is made.


## Completion re-audit: required observability evidence

The continuation audit classified the previous turn as progress (committed
implementation and measured evidence), but did not accept the completion claim
without checking the original scope again. Section 16.3 still lacked firmware
coordination-message counts. FastDyn `759cdc4` adds public versioned observation
storage and native QMP command/frame/byte counters; it changes no clock/grant
semantics. The probe reports setup-inclusive totals and run-only deltas. Nineteen
native/plugin cases pass normally and under address/undefined sanitizers, with
the fragmented peer independently checking exact native traffic counts.
The new five-repetition firmware data in `fastdyn-coordination` retains all
required counters, and supersedes (without deleting) the earlier timing run.
The same audit found that conservative diagnostic records omitted bound/grant
dependencies; this remains open until executable trace evidence is added.

The grant-diagnostic gap is now covered by additive public observation kinds for
channel updates and grant channel/input/activity/limit dependencies. Existing
record layout and kind numbers are retained; headers, generated CFFI, Python
enums and field semantics were updated together. Native tests reconstruct the
10/8/7.3 ms case and correlate the original pending delivery with sequence
coverage. The read-only semantic-ID accessor and scope-qualified JSON metadata
make participant, region, policy and route identities explicit. Child diagnostic
buffers inherit parent settings unless overridden; exported drops include every
retained director. Numerical reached/stop records now retain request IDs too.
Full Meson acceptance: 54/54. Focused sanitizer checks: 5 native suites and 48
Python configuration/process/FMI/factory cases, all passing. Semantic trace and
numerical results remain unchanged with tracing, reset and child buffer overflow.
The continuation audit is still checking remaining explicit trace requirements;
this evidence is not a renewed assignment-wide completion claim.

The transport part of Section 16.1 also needed a direct observation path, not
just envelope codecs and counters. The process bridge now records bounded,
pointer-free versioned envelope metadata before validation/after send admission,
including producer epoch/sequence/coverage and wire/runtime request correlation.
Its capacity follows the runtime trace setting and is zero-allocation when off;
its separate saturating drop count is exported without affecting simulation.
CFFI fields, Python direction enums and compiled layout checks were updated.
Root/two-child/two-worker tests validate every observed prefix and grant/result
correlation, then exhaust a two-slot buffer while retaining the same committed
result. Failure/ownership paths passed the native process sanitizer test and 41
Python runtime/process sanitizer cases. The CLI now saves requested failed-run
traces, with nonconvergence/reject/failure evidence and no false success status.

## Final delivery audit and measurements

The follow-up audit closed concrete observation gaps rather than relying on the
previous completion statement: FastDyn now reports independently verified native
QMP command/frame/byte counters (`759cdc4`); Tempo records channel/queue/activity
justification for grants and actual boundary phase/stop reason (`88399a9`), and
retains nested director metadata, process origin/epoch/coverage and failed-run
exports (`feb6d79`). Tests confirm observation does not alter committed results,
including deliberately undersized diagnostic buffers.

A fresh acceptance build at `feb6d79` passed 54/54 tests with the external reference
FMU. FastDyn's full unit suite passed 371 with 21 skips. Focused sanitizers cover
all changed native/Python observation paths. Captured outputs are listed under
`validation/README.md`; original baseline and earlier milestone logs are retained.

The final performance runs each use one warmup plus five measured repetitions,
sequentially with respect to this task's tests and benchmarks. Raw data is under
`benchmarks/results/runtime-observability` and `fastdyn-observability`. Both loaded
Tempo SHA-256 `3277454f15e5d5548a81e6225f377a442b09238ab220cd9c75cb454f2717817e`.
Every firmware grant reached its exact deadline; all numerical refinement and
committed-trace checks passed. The firmware runtime median is 18.3% slower than
the direct native budget path in this noisy shared-host run, explicitly reported
with ranges and coordination counts. No performance improvement is claimed.

`docs/assignment_audit.md` maps each substantive assignment section to mechanisms,
behavioral tests and limitations. `docs/acceptance.md` retains the individual
T01–T35 map. The roadmap now describes current implemented profiles and remaining
extensions without obsolete exclusions or historical Python loops posing as the
native integration. Distributed Time Warp and unsupported cross-profile
combinations remain setup errors, as specified by the assignment.

The final independent FMI-disabled build passed 50/50 tests. The combined
acceptance command then passed 54/54 Tempo tests, 19/19 downstream native adapter
cases and live firmware at all twelve exact deadlines through 6000000 ns.
`validation/observability-with-adapters.txt` records actual reached times and
native coordination counters. Both working repositories were clean before the
final documentation/data commit; no external service publication was performed.

## Managed fleet follow-up

The user requested one top-level configuration to launch, execute and clean up a
large FMU/FastDyn fleet without manual guest startup. Implemented bounded `count`
expansion for participants/connections/events, shared FMI library discovery with
independent FMU instances, and a setup-only native-instance shutdown hook.
Completed or failed runs stop managed resources; partial runs retain them.
Cleanup continues across instances after one cleanup error and covers interrupted
or partially initialized runs.

FastDyn `936621b` owns the managed launcher through its public `run_config` API.
`launch.machine` embeds a machine in the experiment; `launch.configuration`
references one. Every guest gets isolated QMP/RAM files and a process session.
The parent lifetime pipe is separate from guest stdin and is not inherited by
QEMU. EOF on abrupt controller exit triggers guest cleanup. No Python loop was
added to simulator execution. Explicit socket attachment remains non-owning.
The seventh downstream patch is exported in `integrations/fastdyn/patches/`.

A conservative validation check formerly equated any declared input port with an
unresolved producer channel, rejecting unconnected FMUs. It now requires the
extra channel-bound capability only for actual incoming routes. Existing unsafe
cycle/causality tests pass, and an independent FMU still discovers/reacts at its
exact 0.3 s boundary without fabricated lookahead.

Evidence: 54/54 normal Meson tests; 25 FastDyn native/plugin/lifecycle tests;
200 FMUs with repeated sampled connections and exact hybrid boundaries; 11
focused expansion/ownership tests. The live single-file fleet instantiated 200
FMUs plus 20 real firmware guests, completed 2640 native advances/grants to 6 ms,
and verified every guest's reached tag, QEMU and launcher reclamation, and
private-file removal. A separate abrupt-controller-exit check passed. Captured
results, rendered configuration, hashes and reproducible verifier scripts are in
`integrations/fastdyn/fleet/`; validation logs are indexed in `validation/README.md`.
The live scale run used independent participants and does not claim new FastDyn
GPIO or restoration support. The coupled FMU test separately checks numerical
wiring. Shared-host disk I/O throttling caused a diagnosed repeat-run timeout;
the final verifier used the explicitly configurable `/dev/shm` scratch root.

### Distributed Time Warp follow-up (2026-12-14)

Starting revision: `46919db03bd2360e1e9881a82ba0af21e9bb6f4f` on
`tempo-runtime-policies`. Existing managed-fleet and simulator integration work
was retained. Compiler: Ubuntu GCC 9.5.0; Python 3.12.3. The implementation uses
existing public Time Warp/history services rather than a second scheduler.

Added worker profile 3, native remote checkpoint/restore/release operations,
provisional event frames and all-worker PREPARE/COMMIT acknowledgment before
semantic publication. All LP model state lives in workers; the single authority
owns message/cancellation ledgers and runs one callback at a time. This permits
a complete quiescent GVT cut including held messages. It does not claim autonomous
parallel workers, fault recovery, distributed numerical execution or optimistic
FMI/FastDyn capability. See `docs/distributed_timewarp.md` for the proof boundary.

Public changes are additive ABI-v2 descriptors/functions; existing struct
layouts stay intact. Wire version changes from 1 to 2, with profile negotiation
and explicit rejection of old peers. CFFI declarations, enums and layout/wire
tests were updated together. TOML `coordination.mode="optimistic"` now combines
with `deployment.transport="tcp"` for compatible registered event workers;
unsupported continuous adapters fail before launch.

Validation commands:

```sh
.venv/bin/python tools/generate_ffi_v2.py
.venv/bin/meson compile -C build
.venv/bin/meson test -C build --print-errorlogs
.venv/bin/meson setup /tmp/tempo-dtw-sanitize --buildtype=debug \
  -Db_sanitize=address,undefined -Db_lundef=false -Dfmi=disabled
.venv/bin/meson compile -C /tmp/tempo-dtw-sanitize
ASAN_OPTIONS=detect_leaks=1 .venv/bin/meson test -C /tmp/tempo-dtw-sanitize \
  distributed_timewarp timewarp speculation wire wire_records worker worker_session --print-errorlogs
TEMPO_LIB=$PWD/build/libtempo.so .venv/bin/python benchmarks/run_distributed_timewarp.py
```

The normal suite passed all 55 targets, including the Python aggregate,
installed external policy and configured Reference-FMUs integration. The seven
focused sanitizer targets passed. Initial full-suite failures were stale v1
wire-byte expectations; these were explicitly migrated to v2, retaining
unknown-version/category rejection. The new native distributed test proves the
exact `(11,11,22)` cascade, commitment withholding and reclaimed-prefix replay.
Python tests cover broker hierarchy, committed trace parity, worker death,
budget failure and child cleanup. The benchmark script/raw data and fidelity
comparison are linked in `docs/benchmarks.md`; no speedup is claimed.
Only loopback TCP was exercised. FastDyn/QEMU were not rebuilt for this change.

### December correctness-handoff follow-up

The original acyclic timing fixture remained correct. A new public-API matrix
(`tests/test_repair.c`) added independent analytic histories for pulse, fan-out,
chains, independent sources, positive feedback, prediction invalidation, finish,
endpoints, split runs and reset in both registration orders and three observation
modes. Its same-instant repetition case failed on the starting implementation:
queued outputs reset the legacy stall counter indefinitely. The repaired counter
and microstep closure persist until physical time advances. No delay or quantum
was changed. Receiver/delivery equality and rich input-boundary diagnostics now
protect slot publication; notification outputs are harvested immediately.

P1 now indexes correlated subscription clauses, rejects impossible types/masks,
provides fail-closed checked setup and records receiving reactions with explicit
multi-input membership. Public additions are one checked trace configuration
function and append-only event codes 19–21; layouts and the trace-file version
remain unchanged. CFFI and Python enums/tests were updated. A reset test was
strengthened to normalize sequence, parent and batch references together.

Validation: all 56 Meson targets passed (including Python, installed external
policy and configured FMI reference cases). Address/undefined sanitizers passed
`repair`, `trace`, `compile`, `scheduler` and `causality`, with leak detection.
`git diff --check` passed. Trace predicate before/after measurements are recorded
in `benchmarks/results/trace_filters_repair.json`, including the slower small case.

The full P0–P4 handoff is not represented as complete: the source-only FastDyn
profile does not demonstrate a separately owned plant feeding a receiving guest.
The pinned world submodule was fetched and inspected; a separate generic native
interaction-boundary request was prepared in
`integrations/fastdyn/interaction_request.md` under FastDyn's maintainer convention.
No maintainer message was sent, and no firmware-input/optimistic capability was
advertised without implementation. See `docs/repair_handoff_status.md`.
