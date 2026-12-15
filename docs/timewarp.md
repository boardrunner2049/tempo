# Time Warp policy

Tempo now has a native optimistic event policy selected explicitly by the
compiled name `time_warp` and `tempo_timewarp_policy()`. It uses installed public
runtime/history interfaces only. Every participant is one logical process (LP).
The same registered native event adapter can run under the event reference,
conservative policy, or Time Warp when its capabilities satisfy that policy.

The local profile runs within one operating-system process. Participants must
register all autonomous work, support complete local restoration and replay, and
stage irreversible effects. All connections are exact events. External inputs
must be injected before start. Continuous/numerical participants, composite LPs,
and optimistic/conservative mixed boundaries are not supported.
The [distributed event profile](distributed_timewarp.md) runs model callbacks and
restoration in native workers under one authority and acknowledges global
commitment across all workers before publishing results.

## Native setup and example

Use `tempo_timewarp_config_t` with ABI/version and structure size, limits on
receipt/history records, transport frames and total retained history bytes,
maximum physical-time lead over GVT, and a forward-event batch limit. An optional
participant order is copied and must contain each ID once. The runtime's progress
budget also bounds work per call. The optional statistics pointer is caller-owned
storage borrowed until runtime destruction; it is updated between atomic
operations and reset with the run. It invokes no callback.

```sh
.venv/bin/meson compile -C build
build/examples/native_timewarp
build/examples/native_timewarp --duplicates
build/examples/native_timewarp --anti-first --duplicates
build/examples/native_timewarp --reference
.venv/bin/meson test -C build timewarp speculation --print-errorlogs
```

The example executes the assignment's millisecond cascade. With the time-5 input
held, B/C/D reach provisional values 1/1/2. Releasing it restores affected LPs,
cancels old transmissions and replays to 11/11/22. The sink reads newly committed
semantic records only and receives 22 once at 12 ms. The normal duplicate run
observed three LP rollbacks and two distinct cancellations. The anti-first
variant holds B's original output until after its cancellation, so the canceled
positive never executes. `--reference` runs unchanged adapters under the event
policy and reaches the same committed result without rollback.

The [V2 Python/TOML runner](runtime_configuration.md) selects this native policy with `coordination.mode="optimistic"`; see `examples/runtime/optimistic.toml`. Legacy scheduler configurations still reject it. Python configures the run and reads results; every event, rollback and commitment executes natively.

## Work, transport and cancellation

Before dispatch, the policy drains the complete set of initial injected events
and registered timers into retained receipts and transport frames. Runtime
transmission IDs remain unique outside rollback state. Each receipt owns a copy
of its message, arrival/cancellation knowledge, outstanding frame count and any
provisional execution token. This knowledge is never part of an LP checkpoint.

A work turn receives at most one available transport frame, performs any
resulting atomic rollback transition, computes commitment, and may execute one
LP event. Round-robin selection chooses an LP's least full semantic key, not the
globally earliest event. A callback is atomic. Its emitted effects are copied
into owned transport frames before another callback or GVT calculation. A turn
can scan the bounded reference ledgers; this implementation prioritizes explicit
correctness over large-scale queue/index optimization.

Stragglers compare physical time, microstep and the complete semantic key.
Rollback restores the earliest affected event's checkpoint, invalidates the LP
suffix and queues anti-messages for every emitted transmission, including
self-timers. Valid retained inputs become pending again. Canceled inputs do not.
Receiver callbacks are never invoked recursively by cancellation. An anti-message
can remove a pending positive, roll back a processed positive, or leave a
cancellation record before its positive arrives. Duplicate positive and negative
frames are idempotent.

A replacement send has a new transmission ID even when its semantic key matches
the canceled send. If replacement data arrives before a delayed cancellation,
the receiver pauses that ambiguous same-key input until the cancellation resolves
which instance is valid. Other LPs, transport and commitment processing continue.
A persistent semantic collision with no remaining transport is a diagnosed
progress failure, not an arbitrary tie broken by transmission ID.

The optional native delay rules match source/destination and receive tag, with
separate positive/negative selection. The first matching rule wins. Delay is a
bounded number of dispatcher work turns, never an alteration of logical tags.
Copies configured by the duplicate counts are actual owned frames accounted for
in GVT and retirement. The reverse-delivery option alternates newest-ready and oldest-ready turns to
retain fairness. Changing delivery and LP order changes speculative attempts,
not committed semantics. These controls require no Python callbacks.

## GVT, commitment and retirement

Forward dispatch pauses between callbacks. Rollback transitions are completed
atomically and all generated anti-messages are queued before GVT is calculated.
Candidates are every unfinished received input and every queued or held positive
or negative frame, including duplicate copies. All autonomous work is registered
in this machinery, and external ingress is closed at start. Empty/closed sources
contribute infinity. A temporary enclosing execution ceiling also caps progress;
this does not enable mixed/composite optimistic execution.

GVT is the minimum candidate, or infinity when all registered sources are empty.
Commitment is strictly below GVT. Pending end events remain unexecuted under the
half-open `[start,end)` convention; GVT at or beyond end establishes completion
once earlier results have been released. A speculative LP is not destroyed when
its current input queue is empty.

The history service merges newly committed records from all LPs by semantic key
before exposing them. It releases committed checkpoints but retains the base
checkpoint for the earliest uncommitted event, even when that checkpoint's saved
clock is older than GVT. The policy then retires committed execution handles.

The local transport owns every possible copy; there is no external frame
injection path or reconnect. A canceled/committed receipt is reclaimed only when
its tag is strictly below GVT and its outstanding frame count is zero. At that
point a valid rollback cannot generate a new anti-message for it, and no old
copy can reappear. Until this retirement proof holds, payload, deduplication and
cancellation knowledge remain retained. This rule must not be transplanted to
an external transport without acknowledgement/retirement evidence.

## Limits and current gaps

The maximum lead pauses forward work while transport and GVT continue. Frame,
receipt and byte exhaustion produce explicit resource failure rather than
inventing commitment or dropping inputs. The byte budget covers policy-owned
receipts/frames/configuration and retained execution/checkpoint state. Adapter
snapshot size is known after save; a snapshot that exceeds the remaining budget
is released and the run fails before its event executes. Committed semantic trace
storage belongs to the existing runtime observation/result service, not the
rollback history budget.

Reset frees execution and transport state, resets adapters, increments the epoch
and reimports initial work. Final destruction also releases checkpoints after
failure. Statistics distinguish forwarded positive/negative frames, duplicate
frames, unique cancellations, anti-before-positive cases, retirement, pauses,
forward attempts, GVT and peak retained history. Native runtime statistics supply
checkpoint and rollback counts.

`timewarp` tests cover the automatic cascade, anti-before-positive, duplicate
frames, delayed cancellation/replacement, held-message GVT, prefix reclamation
followed by rollback, equal-tag semantic stragglers, different LP/delivery orders,
cancellation and replacement of generated self-timers, lead pauses, bounded
memory/receipt errors, half-open termination, tracing parity
and reset/repeat. They compare committed semantic records with the ordinary event
reference. `speculation` separately tests the execution/state service.

Provisional assertions and FINISHED reports now use the explicit
[model result contract](results.md), distinct from fatal callback errors. M6
includes generated-timer cancellation/replay evidence and fatal positive/
negative frontier violations at equal physical time with an earlier microstep.
The public history service checks these violations independently of the built-in
policy. See the [acceptance map](acceptance.md), [support matrix](support_matrix.md) and [measurements](benchmarks.md) for final evidence. Distributed support is limited to the coordinator-driven event profile documented above.
