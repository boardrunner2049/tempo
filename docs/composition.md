# Native composite participants

`tempo_composite_bind` binds a real child runtime as one parent participant.
The child retains its own compiled plan, director, participants and clocks; it
is not flattened. A parent invokes the ordinary adapter advance and state
operations. The composite calls public child runtime services and never calls a
leaf adapter or a sibling directly. Registry metadata is used only to validate
ownership and nesting depth.

## Current sampled profile

Create and bind the child, start its selected local numerical director, then
bind it into an unstarted parent. Both runtimes use the same integer nanosecond
start/end. Configure every boundary port with an indexed `tempo_boundary_map_t`.
An input can fan out, but each child input must have exactly one boundary writer
and no compiled internal writer. Each parent output maps once. Port types and
byte capacities must agree. The configuration and map arrays are copied.

Successful binding transfers runtime ownership to the parent. Do not free or
rebind the child afterward; an inspection reference is borrowed. Plans remain
caller-owned and must outlive the complete runtime tree. Failed binding retains
caller ownership of the child. Double adoption, cycles, invalid mappings and
nesting beyond 64 director levels are rejected. Reset and destruction recurse
through the ordinary adapter lifecycle, with one destruction per leaf.

On an advance, the composite sets the child's execution ceiling to the grant,
binds parent samples to the child input boundary, and progresses the child's
actual director. It returns only when all continuous child state has reached
the ceiling; it does not report a requested time as an observed time. A finite
`max_progress_calls` budget diagnoses stalled/excessive child work. The child's
internal communication step and exchange order can differ from its parent's.

The constant input's original sample tag is retained through every wrapper.
An endpoint estimate from Gauss–Seidel remains a numerical estimate, including
its declared use interval. It is not converted into an exact event. The public
`tempo_runtime_bind_sample` service validates and copies a held input at an idle
boundary; it rejects compiled writers, invalid provenance, nonfinite scalar
data, type mismatches and oversized/missing byte payloads. Unconnected parent
inputs require an explicitly bound held interval before numerical execution.

Outputs are copied into parent candidate slots at the reached boundary. Normal
parent sample-view rules decide their visibility. Restorable parent trials use
child runtime scopes: saving a composite saves the director, all relevant child
state, pending work and boundary state recursively. Rewinding the parent also
rewinds child intervals already accepted locally. Releasing an accepted parent
checkpoint accepts its child scope; nested scopes retain provisional status.
Complete restoration and reset are advertised only if the local director and
every relevant child support them. A missing restoration capability is exposed
to parent setup validation, not concealed by a wrapper.

This first binding profile accepts sampled numerical boundaries. It rejects
conservative, periodic and hybrid child directors and initial pending exact
work; it advertises no exact-event reaction or boundary-discovery capability.
It supplies no event conversion, composite output-bound derivation or broker
placement. The separate registered-event profile below supplies registered event
selection, incoming/outgoing boundary routing, and retained parent ingress across
whole-tree restoration. Mixed event-parent/hybrid-child examples and composite
output bounds remain required M4 work. They are not implied by sampled hierarchy.

## Runnable evidence

```sh
.venv/bin/meson test -C build composition --print-errorlogs
build/examples/native_composition
build/examples/native_composition --gauss-seidel
```

The example wraps two coupled integrators in one plant participant. The parent
keeps Jacobi while the child changes from Jacobi to Gauss–Seidel, producing
`(2,2.5)` and `(2,3)` respectively at `0.5 s`, with the same leaf adapters.

`tests/test_composition.c` compares flat and nested numerical results, exercises
both iterative coupling variants through multiple directors, and verifies
restoration, sample provenance, reset and exactly-once destruction. It executes
an actual 64-level tree and rejects adding a 65th level. Focused cases reject
ambiguous maps and double ownership, verify that an unrestorable child prevents
a false restoration claim, and recover the starting state after a child exceeds
its execution budget. These tests prove sampled hierarchy, not event-trace
flat/nested equivalence, which remains outstanding.

## Registered-event hierarchy

`tempo_event_composite_bind` uses the same ownership and map configuration for
a registered-event profile. The child keeps its own event director.
A public `EVENT_DIRECTOR` adapter contract exposes its least pending event and
executes one bounded local unit. `tempo_runtime_progress_budget` lets a parent
supply that unit explicitly, independently of a child's configured batch size.
The root compares full semantic keys across its local queue and child directors.
A wrapper is routing/directing, not another model reaction: it adds neither a
microstep nor a semantic trace record. Root records copy the actual completed
leaf occurrence, preserving its instance, cause, payload and production/receive
tags. The parent's microstep limit also applies to descendant work.

Incoming parent connections resolve through each indexed boundary mapping to
the final child input before the occurrence becomes visible for selection. The
connection's modeled delay is applied once by ordinary emission. Wrapper hops
apply no physical delay and no additional causal step. There is one mapping per
parent input in this first event profile. Autonomous timers in a child are
visible to the root immediately, including events earlier than the parent's
current execution ceiling. Events exactly at the half-open run end remain
pending. Reset rebuilds registered work without changing logical ordering.

Output maps alias child outputs to parent ports. Before execution, the runtime
compiles each leaf output to a contiguous list of final destinations, walking
output aliases upward and input aliases downward. Each entry represents exactly
one modeled connection and retains its delay. Local fanout and exported fanout
share the logical emission counter but have distinct transmission instances.
Effects remain staged on the emitting runtime until its callback succeeds, then
publish directly to the compiled destination queue. No sibling adapter is called
by the composite. Routing tables are runtime-owned and persist across reset;
they are freed on destruction. There is a limit of 65,536 resolved routes per
runtime. This is local routing metadata, not a cross-process wire format.

Before root initialization, the hierarchy assigns leaf ordering IDs by globally
unique configured leaf names and rebuilds pending ordering. Wrapper names do
not affect these IDs. Initial semantic-key collisions are rejected; independent
external seed streams must use a common identity convention. The resource
limits are 64 director levels and 65,536 leaves. Initialization registers timers
or injects events; initialize-time output emission is rejected in this profile
so assembling/resetting wrappers cannot lose an early output.

This profile currently rejects numerical/hybrid or conservative parent
coordination. Complete restoration requires each leaf to support complete
checkpointing and staged effects, and every local director to save its state. Local leaf-to-leaf connections inside a child
remain normal event connections; enclosing input and output connections are supported.
These limitations remain implementation work, not completed M4 combinations.

```sh
.venv/bin/meson test -C build event_composition --print-errorlogs
```

The test compares normalized flat/nested committed keys, production times,
payloads and causal references at multiple depths, including 64 levels. It also
checks one parent work unit against a larger child batch budget, input delivery
through several wrappers with zero and positive delay, instance preservation,
ordered same-time reactions, reset/repeat, end deferral, bounded zero-time cycles,
ambiguous names and colliding initial ingress keys.

Export tests compare flat and nested local-plus-sibling fanout, with five output
wrappers and three input wrappers, two identical occurrences, both zero and
positive connection delays, causal references and reset/repeat.

## Event-tree scopes and retained inputs

A scope opened on the parent recursively checkpoints all event children, their
local directors, input/output candidates, queues, logical counters and execution
ceilings. Executed leaf records propagate to parent diagnostics as provisional;
committed accessors at every level hide them until the outer scope accepts.
`tempo_runtime_last_execution_event` exposes a borrowed provisional-aware record
for director coordination, not irreversible output. A child effect routed to a
sibling is covered by that sibling's scope. Advancing an independently scoped
child against an irrevocable parent/sibling is rejected.

For new external input during a trial, call `tempo_runtime_receive` at the root
boundary. It preserves the supplied semantic key and occurrence identity while
resolving input aliases. Only the final leaf retains the owned receipt outside
snapshots, and every enclosing runtime waits for rewind. Before restoring any
sibling, the runtime validates new receipts against all saved child clocks and
enclosing semantic prefixes. An input later than an idle child's clock but
earlier than its parent's saved prefix still requires an older parent scope.
Rewinding an ancestor invalidates younger tokens, retains new receipts, restores
queued internal effects once, and discards the provisional trace suffix.
Transmission IDs remain outside rollback; newly emitted replacements get fresh
IDs. This is coordinated tree restoration, not an anti-message protocol.

The event-composition test snapshots a pending sibling delivery, restores and
replays it, receives two later-arriving inputs through three wrapper levels,
rejects an insufficiently old checkpoint before either sibling changes, then
rewinds the enclosing scope and accepts six reactions exactly once. It also
checks nested acceptance, duplicate receipt, epoch/reset behavior, absent child
restoration, callback failure during partial checkpointing, and destruction with
pending provisional work and dirty ingress. All checkpoint resources are
released on these paths.
