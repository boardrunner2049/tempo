# Provisional event execution service

`tempo/speculation.h` supplies native event-LP history operations to public
policies. It is the execution/state portion of M6, used by the native
[Time Warp policy](timewarp.md). The service test explicitly drives delivery,
cancellation and frontier selection; the separate `timewarp` test exercises
automatic transport, receipt ledgers, GVT and bounded dispatch.
Worker profile 3 supports coordinator-driven distributed event Time Warp through
the versioned commitment hook; see [distributed commitment](distributed_timewarp.md).

Enable the service during policy creation after participant initialization.
Every participant must be an event-only leaf with complete registered autonomous
work, replayable state, complete save/restore/release callbacks and staged
external effects. All connections must be exact events. Advancing, composite,
numerical, periodic and conservative coordination modes cannot share this
service. The descriptor has ABI/version and size fields plus record and retained
history byte limits. Other policies allocate none of this history.

Transfer initial registered timers and injected events with
`tempo_speculation_take_initial`. Each returned owned message must enter the
policy's inbound/transport ledger and eventually be freed with
`tempo_message_release`. A policy must retain that knowledge independently of
participant snapshots. Executing a borrowed retained input copies it into an
opaque `tempo_execution_t`, checkpoints its participant, and invokes the same
native event reaction implementation used by ordinary event dispatch.

An execution token owns its input copy and every emitted effect, including
self-timers. Effect tags, physical delays, semantic keys and payload copies use
the ordinary exchange mechanism. Effects are captured rather than put on the
ordinary delivery queue. The policy must register each transmission in its
transport/receipt service before considering progress or commitment. Slot values
and local speculative clocks can change; committed event accessors remain empty
until explicit commitment. Diagnostic EVENT records carry a nonzero attempt ID.

A straggler can precede work by full semantic key, including at equal physical
time and microstep. Execute rejects such out-of-order LP input without consuming
it. The policy finds the earliest affected execution and calls rollback on its
token. The service restores that checkpoint and marks that LP's entire later
provisional suffix UNDONE. Other LPs and caller-owned input/anti-message ledgers
are untouched. Tokens keep their input/effect copies until released, allowing
the policy to cancel exact old transmission instances and replay valid inputs.

Logical emission counters are restored; transmission-instance allocation and
origin sequence numbers are not. Replacement sends retain semantic order while
having fresh identities. The policy must queue anti-messages for all invalidated
outputs and complete the cancellation transitions before commitment. This service
does not call another LP recursively or infer which received input is canceled.
UNDONE tokens block commitment until the policy releases them after recording
those transitions. PROVISIONAL tokens cannot be released without rollback or
commitment. Runtime destruction and reset release all remaining resources.

`tempo_speculation_commit(runtime, frontier)` requires a frontier proven by the
policy at an idle callback boundary. The service checks monotonicity and its
remaining initial queue, but cannot inspect a caller's private transport. A valid
Time Warp policy must include held positives, queued anti-messages, unfinished
LP work, separate autonomous timers and external ingress promises, as specified
in the assignment. Passing a guessed frontier is a policy contract violation.

Only records strictly below the frontier commit. The service sorts newly
committed records across LPs before publication, copies them into the committed
semantic trace and releases their checkpoints. The policy may now release those
COMMITTED tokens after updating its retirement ledgers. External sinks read only
the committed records; candidate values are not final outputs.

The checkpoint before the earliest still-provisional event remains even when
its saved local clock precedes GVT. Rollback validates the target event against
the frontier, then uses that base state while preserving committed progress.
This is why deleting all snapshots whose *saved clock* precedes GVT would be
incorrect. Retained history limits fail explicitly; they never force GVT forward
or discard replay state. Negative callback returns remain terminal infrastructure/contract failures.
The explicit [model result service](results.md) retains assertions and FINISHED
reports with execution tokens until rollback or commitment.

Run:

```sh
.venv/bin/meson test -C build speculation --print-errorlogs
```

The public-header/shared-library test executes provisional `B=1,C=1,D=2`, restores
the three LPs, retains the held earlier input, and replays to `11,11,22`. Only the
corrected D event is visible to a committed sink. It also commits/reclaims a
prefix before rolling back the earliest uncommitted suffix, checks equal-tag
semantic ordering, distinct replacement transmission IDs, reset epochs, bounded
record/memory failures, malformed input, end exclusion, and tracing on/off.
This proves state/reaction mechanisms. Automatic cascade, anti-before-positive,
duplicate-frame and in-flight GVT tests are registered separately as `timewarp`.
