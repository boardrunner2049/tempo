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
whole-tree restoration. The hybrid profile below adds delegated continuous advancement and exact
boundary reactions. Transactional interval-effect exports are described below; registered-event output bounds are documented below. Unknown advancing-child bounds remain unknown; sampled hierarchy does not imply a conservative grant contract.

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
its execution budget. These tests prove sampled hierarchy; the registered-event tests below prove
normalized event-trace flat/nested equivalence.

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

This registered-event profile supports event or conservative parent coordination
for a complete registered-event tree. A hybrid parent may coordinate its
registered work alongside advancing regions;
the hybrid composite profile below supplies advancing child directors. Complete restoration requires each leaf to support complete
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

## Hybrid child directors

`tempo_hybrid_composite_bind` binds a started local hybrid runtime through the
same ownership, time-base, depth and copied-map rules. In this initial profile,
all mapped input ports are exact event boundaries. Sampled input connections
are rejected; numerical coupling within the child remains available. Output
candidates copy from mapped child outputs, while exact emissions made during
boundary reactions route through ordinary compiled output aliases. Mapped
children must support exact reactions, complete staged restoration, and either
variable pre-event advancement with complete boundary discovery or registered
event work. The child's own numerical method and communication step remain
independent of its parent's.

`tempo_hybrid_composite_bind_mixed` extends this binding with an explicit
`input_kinds` array indexed by input mapping. Each entry is `TEMPO_COMM_EVENT`
or `TEMPO_COMM_SAMPLED`; the runtime copies it. The all-exact entry point keeps
its existing behavior. Connected and nested boundary kinds must agree. Sampled
maps require a child with constant-input capability. The composite advertises
that capability only when it has a sampled input map; individual maps still
reject incompatible event/sample access. Exact injection and retained ingress
cannot enter sampled maps, and sample binding cannot enter exact maps.

At advance, each sampled boundary copies the parent's held estimate into the
child before executing its local director. Child substeps hold that estimate,
preserving its original sample tag. A future endpoint estimate from a parent
Gauss–Seidel or iterative sweep is valid over its declared interval; it does
not advance an exact boundary's tag. At every wrapper the use interval is
restricted to the authorized subinterval. Unconnected sampled boundaries
require an explicit `tempo_runtime_bind_sample` value and interval. There is
no implicit default hold, conversion, or delayed-signal resolver. Exact event
maps retain the routing and transactional rules below.

For a runnable mixed example:

```sh
build/examples/native_hybrid --mixed
build/examples/native_hybrid --mixed --adaptive
```

Both use three directors, an exact command at 0.3 s and an explicitly held
sampled gain of 2 over `[0,1 s]`. They report `x=1.400000000` at 1 s with one
reaction at 300000000 ns. The same leaf adapter also runs the all-exact example.
A grant beyond a held input's declared interval fails; wrappers cannot silently
extend the user's approximation interval.

The hybrid suite checks one and three wrapper levels, both participant orders,
Jacobi/Gauss–Seidel, iterative convergence, sample provenance, reset, and child
substeps. It also checks exact interruption at 0.3 s with adaptive execution,
explicit unconnected endpoint estimates, missing capabilities, incompatible
nested kinds, and prohibited event/sample conversion.

Continuous advancement delegates to the child director within the parent's
ceiling. It returns an early event boundary without consuming that occurrence.
The parent restores/retries its enclosing interval when needed. A reached
ceiling requires every child clock, including registered-event participants, to
report that time; an empty pre-boundary queue is insufficient. Once all parent
participants reach the boundary, recursive discovery and explicit delegated
reaction dispatch process the leaf occurrence. Wrapper hops add no time,
microstep or committed reaction. Candidate outputs refresh after reactions,
and normal sampled-view rules control their later numerical use.

Root trial boundary inspection includes pending descendant work. Numerical
history comparisons include descendant queues as well as locally staged
outputs, with a bounded copied view. Scope checkpointing covers child models,
local directors, pending events and logical counters. A numerical-only parent
rejects an event director instead of ignoring its boundaries.

Run the three-director example with unchanged integrator adapter code:

```sh
build/examples/native_hybrid --nested
build/examples/native_hybrid --nested --adaptive
```

Both report `x=0.700000000 reached=1000000000 ns input=300000000 ns events=1`.
The inner directors use explicit Gauss–Seidel ordering and 100 ms steps; the
outer director uses Jacobi with a 1 s maximum interval and optional step doubling.
The tests additionally compare flat/nested normalized keys, production tags and
causes under reversed registration, depths one and three, zero/positive delays,
iteration, adaptive stepping, zero-time boundaries, registered timers and reset.

## Trial exports across directors

A native hierarchy now journals each candidate delivery in every active
source-side interval, including enclosing and nested adaptive trials. Entries
identify the destination runtime and unique transmission instance; the queue
owns the payload. An interval export needs a common enclosing trial covering
source and destination. Neither siblings nor ancestors may consume those
occurrences until the enclosing intervals accept: exact descendant dispatch is
rejected while an ancestor interval is open.

Rewind removes only identified trial occurrences from the existing queues. It
does not replace a sibling queue with an old snapshot, remove unrelated inputs,
or rewind receipt knowledge. Child checkpoint restoration still restores model,
director and local pending state. Repeated removal is harmless when an inner
rollback already removed a delivery. Released child journals do not erase the
parent's rollback responsibility. Acceptance clears provisional markers only
when no enclosing trial or scope remains.

Trial boundary inspection and semantic effect comparisons include journaled
exports even when their destinations are outside the child's local tree.
Rejected attempts therefore cannot be accepted just because local numeric
outputs converge while their exported event histories differ. Journals are
allocated only for hierarchy execution that actually delivers trial effects.
Their retained capacity contributes to state-memory counters. `max_pending`
bounds each trial's retained delivery entries; canceled entries are pruned
before reporting exhaustion. Exhaustion fails the trial and restores state.

The hybrid suite exercises source-child to sibling-child, source-child to a
parent-local receiver, and parent-local source to child receiver. It varies
registration order, hierarchy depth, child iteration, parent iteration and step
doubling, and zero/positive connection delay. A source emitting in an interval
at 0.3 s delivers exactly once after retries, with original production time and
modeled receive time. Unrelated queued equal-valued inputs retain their identity
and execute independently. Tests also cover explicit rejection of descendant
reaction during an ancestor trial and journal exhaustion without accepted output.
This local coordinated rollback mechanism is not Time Warp: it does not process
stragglers, anti-messages, or distributed commitment.

M4 still needs general sampled input boundary mappings for the hybrid profile
and conservative composite bounds. Process transport and optimistic commitment
remain separate required milestones.


## Conservative registered-event trees

A conservative root can coordinate registered-event child directors without
changing leaf adapters. The children keep their local event policies. The root
selects the least semantic event across the tree and checks its channel promises
before delegating exactly one leaf reaction. No wrapper reaction is invented.
`tempo_runtime_activity_bound` derives an open production bound from the least
pending descendant event; an empty child may contribute infinity only under its
complete registered-work contract. Advancing/opaque composites report unknown
through this operation. The coordinator incorporates descendant pending work
even when a custom bound provider supplies the autonomous-work promises.

Compiled leaf routes retain the runtime that owns each modeled connection.
Publication validates that owner's channel promise, enqueues the effect at its
actual destination, and only then advances the boundary export coverage. This
local aggregate counter is separate from the original leaf transmission ID,
epoch, logical key and emission sequence. It is not a wire-protocol replacement
for producer-origin coverage. Internal queues and root input promises constrain
progress; wrapper depth does not add lookahead or delay.

The first conservative hierarchy profile requires registered work at the root
and throughout the children. It rejects advancing participants, hybrid child
directors and external director adapters lacking compiled boundary routes.
It does not yet derive external grants for a continuous/hybrid child. Numerical
trial restoration remains under the hybrid profile; conservative grants cannot
be revoked by invoking that restoration service.

```sh
build/examples/native_events --nested --conservative
.venv/bin/meson test -C build event_composition coordination --print-errorlogs
```

The example uses three directors and reports two identical deliveries at 3:1
and three committed reactions. Tests compare normalized flat/nested records,
including causes, at depths up to 64 directors, two equal occurrences, zero and
positive physical delays, exported/local fanout, and reset. A custom provider
with no additional autonomous work cannot conceal pending child work; exported
channel coverage reaches two only after both original occurrences are queued.
