# Observability

tempo is meant for dynamic analysis, not only for running simulations. The
relationship worth seeing is a causal chain that crosses participants:

```
Firmware A writes an actuator command
        |
        v
the physical model changes
        |
        v
the sensor value changes
        |
        v
Firmware B observes the new sensor value
```

Making that visible is an architectural requirement, so logical time,
participant identity, communication, and synchronization are all exposed
through one mechanism rather than through logging added afterwards.

## Observing is not synchronizing

This is the distinction the whole design turns on. Every event is one of two
kinds:

- **OBSERVE** — written to a trace buffer; execution continues.
- **SYNCHRONIZE** — control returns to the scheduler.

```
Firmware reads an internal UART register        -> OBSERVE
Firmware transmits a packet Firmware B consumes -> SYNCHRONIZE
```

Millions of events can be recorded without stopping a participant millions of
times. Stopping QEMU for every function entry would destroy the throughput
that made integrating with it worthwhile in the first place.

In a trace, `tempo-trace dump` marks these `[obs]` and `[sync]`, and in Python
`Event.synchronizing` tells them apart.

## V2 diagnostics and committed records

The versioned runtime has two views. `tempo_runtime_observations` returns bounded
structured diagnostic records (kind, participant, logical tag, instance/trial
and value). Request, grant, reached, bound, trial, rollback, cancellation and GVT
operations emit their own kinds. Dropped diagnostics are counted explicitly.
`tempo_runtime_committed_event` returns owned accepted message records, including
source/destination ports, production/receive tags, full semantic key, causal
identity and typed payload. Time Warp releases these only below GVT; numerical
trials keep candidate effects private until acceptance by every enclosing scope.

The V2 Python trace JSON separates `diagnostics` and `committed`. Committed
records normalize transmission IDs and use stable ordering identities and
causal record references, permitting flat/nested and dispatch-order comparisons.
Transport epoch/sequence diagnostics remain implementation details and are not
used as semantic order. See [runtime API](runtime_api.md), [model results](results.md)
and [transport](../transport/README.md). Enabling observation does not authorize
progress or force an adapter stop. Trace-on/off/reset comparisons are acceptance
checks; [measurements](benchmarks.md) include observed buffer loss.

## The legacy event record

The legacy trace format uses a fixed-size 48-byte diagnostic record:

```c
struct tempo_event_header {
    uint64_t logical_time;
    uint64_t sequence;
    uint32_t participant_id;
    uint16_t type;
    uint16_t flags;
};

struct tempo_event {
    tempo_event_header_t hdr;
    uint32_t             microstep;
    uint32_t             arg0;    /* slot / connection / port index   */
    uint64_t             arg1;    /* address, value bits, target time */
    uint64_t             cause;   /* parent sequence, 0 if unknown    */
};
```

Fixed size keeps ring-buffer indexing to a mask and keeps the writer
allocation-free. `sequence` is the global deterministic ordering.  `cause`
carries the sequence number of the causing event, which is what makes
cross-participant causal chains reconstructable offline.

The scheduler populates it for `route_deliver`: the cause is the sequence of
the `port_write` that produced the value. `TEMPO_EVF_HAS_CAUSE` says the field
is meaningful, which a bare zero cannot -- record zero is a legitimate parent.
Adapters can set it for their own events too.

## Type namespaces

The core reserves only the low range, so adapters add their own types without
the scheduler learning about them:

| Range | Owner |
| --- | --- |
| `0x0000`–`0x00FF` | scheduler core |
| `0x0100`–`0x01FF` | FastDyn adapter |
| `0x0200`–`0x02FF` | FMI adapter |
| `0x0300`–`0x03FF` | world / physics |
| `0x8000`–`0xFFFF` | user analyses |

Core types: `sim_start`, `sim_end`, `participant_run`, `participant_stop`,
`time_grant`, `sync_point`, `microstep`, `port_write`, `port_read`,
`route_deliver`, `message_send`, `message_receive`, `mmio_read`, `mmio_write`,
`interrupt`, `world_get`, `world_set`, `reset`, `user_event`.

## Selective tracing

Tracing is selective by construction. Asking for MMIO writes from one
participant at one address must not mean generating and discarding everything
else.

```python
sim.subscribe(participant="flight", event="mmio_write", address=0x40012000)
```

```toml
[[subscriptions]]
participant = "flight"
event = "mmio_write"
address = 0x40012000
```

Subscriptions are compiled into native filters before the run, and the
no-observer path at every emit site is a single predictable branch:

```c
if (TEMPO_UNLIKELY(tempo_trace_wants(tr, type, pid)))
    tempo_trace_emit(tr, ...);
```

Those are two different predicates on purpose. `tempo_trace_wants()` is the
cheap gate -- "could anything want an event of this type, from this
participant?" -- and is deliberately ignorant of the event's value, so a caller
never has to compute one to discover it is not being recorded.
`tempo_trace_emit()` is authoritative: it applies the subscription list,
including the value match, and returns the sequence number it assigned or
`TEMPO_SEQUENCE_NONE` if nothing was stored.

That split matters because the value match is the whole point of the `address`
argument above. An `arg_mask` of zero matches any value, so a subscription that
does not care about the payload costs nothing extra.

With no subscriptions at all, the compiler records the scheduler's own
decisions — low volume, and almost always what you want to see first — and
leaves high-volume adapter namespaces off.

Post-hoc filtering in Python (`trace.events(type=...)`) is a different thing:
it selects among records that were already produced. Use `subscribe` to avoid
producing them.

## Observe versus intervene

Some analyses need to stop execution rather than watch. That is explicitly the
slow path, and it is spelled differently -- but **it is not implemented**:

```python
sim.subscribe(participant="flight", event="mmio_write",
              address=0x40012000, break_on=True)   # raises
```

Stopping a participant on an event needs the participant itself to check
subscriptions and return early, which no adapter does yet. So `break_on`
raises `NotImplementedError`, and `TEMPO_SUB_BREAK` is refused by the
federation compiler with a diagnostic, rather than being accepted and quietly
doing nothing. A flag that silently fails to intervene is worse than one that
will not compile.

The distinction itself is still the right one, and the flag is kept for when
the mechanism exists; see `docs/roadmap.md`, phase 3.

## Trace buffers and files

Events go into a preallocated ring buffer. No JSON is produced on the
execution path. A full buffer either drops records and counts them, or
overwrites the oldest — the choice is explicit, and `trace.dropped` says what
happened, so a truncated trace is never mistaken for a complete one.

The file format is a 64-byte header (`TEMPOTR1`) followed by packed records.
Conversion happens in a separate tool:

```console
$ tempo-trace info run.trace
$ tempo-trace dump run.trace
$ tempo-trace dump --format=jsonl run.trace | jq .
$ tempo-trace dump --format=csv   run.trace > run.csv
$ tempo-trace dump --format=chrome run.trace > run.json   # chrome://tracing
```

Or in Python:

```python
from tempo import TraceFile
trace = TraceFile.load("run.trace")
for event in trace.filter(type="mmio_write"):
    print(event)
```

## Reading a chain out of a trace

Because every record carries a logical time, a stable participant id, and a
global sequence number, a causal chain is recoverable after the fact:

```console
       3ms  firmware_a   wrote        # actuator command
    3500us  world        received
    4500us  world        wrote        # angular velocity changed
       5ms  firmware_b   received     # sensor value observed
```

That output comes from `examples/motor_and_sensor.py`, built from
`port_write` and `route_deliver` records alone. A richer cross-participant
analysis — following one value through the federation and reporting where it
surfaced — is phase 8; the information it needs is already in the records.


## Grant justification and director identity

Conservative execution emits additive `CHANNEL_BOUND`, `GRANT_CHANNEL`,
`GRANT_INPUT`, `GRANT_ACTIVITY` and `GRANT_LIMIT` diagnostic kinds. A changed
channel record captures its effective receive bound, endpoint phase and covered
producer sequence. The request-specific records identify every considered
incoming channel, pending message, known local activity and execution ceiling.
They may precede a WAITING result; a record is never permission to execute.
`GRANT` and `REACHED` carry their boundary phase, and `STOP` carries the actual
adapter stop reason. Numerical reached/stop records retain the trial and request
IDs so rejected trials remain identifiable.

The existing record layout and kind numbers remain unchanged. The new kind
field interpretations are documented beside `tempo_observation_t`; previously
unused GRANT/REACHED `value` now reports phase. `trial` is a route index for channel
records, and a pending transmission identity for `GRANT_INPUT`, rather than a
numerical trial ID. Consumers must interpret fields according to kind. Covered
sequences and identities remain integer fields; no 64-bit counter is converted
to a floating-point payload. Epoch comes from the owning runtime and reset clears
the diagnostic history. `tempo_runtime_semantic_id` exposes actual native
ordering identities after root assembly rather than asking consumers to guess
from registration order.

V2 JSON exports a `regions` table containing scope path, configured region name,
policy/settings, epoch, local participant names/semantic IDs, compiled route
indices and endpoints, and capacity/drop counts. Every diagnostic record carries
its scope/policy/name context. Child traces inherit their parent's capacity unless
the child explicitly configures tracing; explicit overrides are respected.
Export includes retained child records and sums drops across the director tree.
Records are concatenated by region, preserving each region's execution order;
this is not a fabricated global diagnostic chronology. Committed event order
continues to come from the native semantic key and is unaffected by this export.

`test_coordination.c` reconstructs the 10/8/7.3 ms request/grant/reached case and
checks that the original delayed input's message ID and producer coverage appear
in grant justification. Python tests compare traced/untraced committed results,
check route and semantic identity maps, verify reset epochs, and inspect nested
local directors with inherited and exhausted child diagnostic buffers.

## Transport and failed-run exports

The authoritative process bridge has a bounded, public envelope-observation
buffer. V2 JSON stores it under `transport`, separately from region records and
committed model events. It retains original producer epoch/sequence/coverage,
source/destination/origin endpoints, wire request and correlated runtime request,
and payload length. SEND is queue admission and RECEIVE is decoding before
validation, not proof of delivery or permission to advance. Pointer-free record
layout, lifetime and overflow semantics are documented in `tempo/process.h` and
[the transport contract](../transport/README.md#bounded-authoritative-transport-diagnostics).
No transport observation is used for simulation ordering.

`tempo-run --trace FILE` now writes available diagnostics even when native
execution fails. The V2 JSON includes the failure text; rejected trials and
prior committed results remain distinct. Exit status remains nonzero and no
successful-completion message is printed. Setup errors occurring before a
runtime exists still produce the configuration diagnostic rather than a fake
execution trace. The native numerical nonconvergence CLI regression checks
that the failed trial has no committed effects and its reject/failure records
survive export.

## Indexed clauses and receiving-reaction provenance

Subscription setup sorts complete clauses into `(participant,type)` buckets.
An event searches at most four relevant keys: exact/exact, wildcard/exact,
exact/wildcard and wildcard/wildcard. Only those clauses' argument predicates
are evaluated. Namespace masks remain coarse prefilters and cannot authorize a
cross-clause or namespace-alias match. The compiler rejects out-of-range event
types, impossible nonzero mask/value pairs, reserved fields and unknown flags.
Scheduler-generated `TEMPO_ID_ANY` records require a participant wildcard.

`tempo_trace_configure_subscriptions` is the checked setup entry point. It
copies/indexes the list and returns allocation/configuration errors. Failed
setup disables acceptance rather than silently widening the trace. The old
void setter remains as a compatibility wrapper with fail-closed behavior.
BREAK remains rejected, including by this checked setup API.

Three append-only core event codes extend the existing 48-byte v1 record:
`input_batch` (19), `batch_member` (20), and `reaction` (21). No layout or file
header changes are made. A single-input reaction names its delivery as parent.
A multi-input reaction names an input-batch record; each membership record names
its delivery in `cause` and that batch's sequence in `arg1`. A write produced by
input notification or the corresponding same-time evaluation names the reaction.
This records a reaction's input context, not dynamic taint or a claim that only
the last input mattered. Ordinary future advancement does not inherit that
single reaction as a falsely precise cause.

All parent fields require `HAS_CAUSE`. Filtered/dropped parents are represented
as unknown, never inferred from record counts. Membership is omitted when its
batch or delivery was not stored. Overwritten parents retain unique old IDs,
so a lookup finds absence rather than an unrelated replacement. Clearing a trace
preserves the sequence allocator; a fresh trace starts a fresh identity domain.
Reset comparisons normalize both parent and batch-membership IDs when retaining
a trace across reset. Trace insertion order remains execution order and is not
promised to be globally sorted by logical time.
