# Native process transport

The native framing and reliable-stream layer is implemented in
`src/transport/wire.c`, exposed by installed `tempo/wire.h`. It executes entirely
in C. Linux sockets are the first supported IO profile. Python/CFFI can construct
configuration or inspect a frame; no Python callback participates in IO.

Native broker routing is implemented as described below. The authoritative
coordinator, reusable participant worker and run-state validation remain M5 work. A working frame codec is not a
completed distributed scheduler. Distributed Time Warp remains unsupported.

## Version 1 envelope

All integers are unsigned, fixed width and big endian. Every frame begins with
exactly 64 bytes, followed by exactly `payload_length` bytes. There is no C
structure padding, pointer or host byte order on the wire.

| Offset | Bytes | Field |
|---:|---:|---|
| 0 | 4 | ASCII `TMP1` magic |
| 4 | 2 | Protocol version, 1 |
| 6 | 2 | Header size, 64 |
| 8 | 4 | Payload length |
| 12 | 2 | Message category |
| 14 | 2 | Reserved flags, must be zero |
| 16 | 8 | Run/epoch ID, nonzero |
| 24 | 4 | Original source routing ID |
| 28 | 4 | Destination routing ID |
| 32 | 4 | Original producer stream ID |
| 36 | 4 | Reserved, must be zero |
| 40 | 8 | Original stream sequence, nonzero |
| 48 | 8 | Request ID, zero when not applicable |
| 56 | 8 | Covered effect-sequence prefix of the origin stream |

Categories 1–14 are REGISTER, CAPABILITIES, INITIALIZE, READY, TIME_REQUEST,
BOUND_UPDATE, TIME_GRANT, INPUT_BATCH, OUTPUT_BATCH, EVENT, REACHED, FAILURE,
FINISHED and SHUTDOWN. Codes 0x100–0x1ff reserve a future extension range for
state, cancellation and commitment. Version 1 rejects them and all unknown
categories, versions, header lengths or flags. Nothing guesses a compatible
layout or silently truncates a payload.

The codec validates the envelope. Message-specific payload schemas and run-state
checks belong above this layer; the implemented typed subset is documented below. In particular, it does not authorize a grant,
make a bound effective, consume a stale request or deduplicate a simulation
event. Two equal frames remain two parsed frames. A coordinator must validate
epoch, request ID and producer coverage against its own state before acting.
Broker forwarding must retain origin/sequence/coverage and the serialized
payload; a hop-local sequence cannot substitute for producer coverage.

The configured payload limit is applied before allocation and cannot exceed
16 MiB. Zero-byte payloads are valid. The control handshake will negotiate an
endpoint limit no larger than both peers' configuration. Until that handshake
exists callers supply matching explicit limits. Event payloads will also obey
the compiled port and runtime limits, independently of this envelope limit.

## Ownership and partial IO

`tempo_wire_encode` copies its borrowed message/payload into an owned immutable
frame. `tempo_wire_message` and `tempo_wire_bytes` return borrowed views that
expire with the frame. `tempo_wire_feed` consumes at most one frame and reports
how many input bytes were used, so a caller can submit the remaining bytes of a
concatenated stream. A completed frame transfers to the caller. A decoder owns
only its partial frame; destruction frees it. A malformed frame poisons the
decoder, preventing unsafe resynchronization after a corrupted length. Clean
EOF is valid between frames; EOF within a header or payload is a diagnosed error.

`tempo_wire_peer_new` takes ownership of a connected stream descriptor only on
success and makes it nonblocking. Its configured endpoint name is copied.
`tempo_wire_send` transfers a frame only on success. Queue overflow leaves it
with the caller for retry; no required frame is dropped. The write budget counts
serialized allocations including headers until each whole allocation is freed,
not just unsent bytes. Decoder memory is bounded separately by one permitted
frame. Both budgets are independent of simulated time.

`tempo_wire_flush` and `tempo_wire_receive` perform bounded native IO, handling
partial syscalls, EINTR and EAGAIN. The event loop supplies a positive byte budget
and polls readiness; the functions never block waiting for network progress.
Send uses `MSG_NOSIGNAL`, so a peer failure becomes an error instead of killing
the process. Errors are sticky and name the endpoint and operation. A read
half-close still permits pending replies to be written. Destruction closes the
owned descriptor exactly once and frees every partial or queued frame. There
is no automatic reconnect, reset of protocol state, or simulated-time advance
on a socket timeout.

## Executable evidence

```sh
.venv/bin/meson test -C build wire --print-errorlogs
```

The public-library test checks exact golden wire bytes, every two-fragment split,
bytewise parsing, concatenated duplicate frames, all categories with empty
payloads, oversize/unknown headers, poisoned decoders, EOF at every partial
position, bounded writes, backpressure/EAGAIN, half-close and peer failure.
A 1 MiB binary payload survives a small socket buffer without truncation.

A forked native worker and parent exchange TIME_REQUEST, TIME_GRANT and REACHED
frames over loopback TCP using 7/11-byte IO budgets. Request ID 42 retains three
distinct typed times (10 ms requested, 8 ms granted, 7.3 ms reached). The parent reaps
the worker, including bounded error cleanup. These numbers test framing only;
they do not claim a simulator ran or that a coordinator validated the grant.
Only one host and loopback TCP were exercised; no multi-host run is claimed.

## Typed conservative payloads

Installed `tempo/wire_records.h` defines pack/unpack operations for the following
version-1 schemas. All fields use the envelope's big-endian convention. Tags
are exactly `time_ns:u64, microstep:u32`, with no native padding. The request ID
is carried once in the envelope; unpack reconstructs the corresponding native
record. Pack requires matching IDs rather than silently replacing either one.

| Category | Payload bytes | Fields in order |
|---|---:|---|
| TIME_REQUEST | 12 | Desired tag |
| TIME_GRANT | 16 | Allowed tag, boundary phase:u32 |
| REACHED | 20 | Reached tag, boundary phase:u32, stop reason:u32 |
| BOUND_UPDATE | 20 | Bound tag, boundary phase:u32, known:u32 |
| CAPABILITIES | 40 | Features:u64, period:u64, phase:u64, resolution:u64, fixed step:u64 |

Boundary phase is 0 for pre-event/open and 1 for closed. REACHED reasons use the
public 0–4 target/event/blocked/finished/error enumeration. A reached record is
not rewritten to its requested or granted time. Finite operation tags and valid
phases/reasons are required. A bound takes epoch/coverage from the envelope;
its covered prefix must precede its own frame sequence. Unknown is encoded as
`known=0, tag=(0,0), phase=0`. Infinity is accepted only as a known, closed bound
with microstep zero. These representations distinguish unknown from infinity
and an open boundary from a closed boundary.

Capabilities carry only declared fields; the receiver constructs its native ABI
prefix. Unknown feature bits and malformed timing values are rejected. Decoding
a feature does not prove the worker implements it: runtime admission still must
compare actual adapter callbacks/capabilities with the compiled policy.

EVENT has a 128-byte fixed record followed by its owned byte payload:

| Offset | Bytes | Field |
|---:|---:|---|
| 0 | 8 | Transmission instance |
| 8 | 8 | Causal parent instance (zero when unavailable) |
| 16 | 8 | Trial ID, must be zero in this conservative profile |
| 24 | 8 | Original model epoch, must match envelope epoch |
| 32 | 8 | Original model effect sequence |
| 40,44 | 4 each | Model source and destination IDs |
| 48,52 | 4 each | Source and destination local ports |
| 56,60 | 4 each | Modeled connection ID and message flags |
| 64 | 12 | Production tag |
| 76 | 12 | Receive tag |
| 88,92 | 4 each | Semantic source/destination ordering IDs |
| 96 | 8 | Logical emission counter |
| 104 | 4 | Semantic port tie-break |
| 108 | 4 | Public payload type (bool/int64/float32/float64/bytes) |
| 112 | 8 | Canonical scalar bits |
| 120 | 4 | Byte-payload length |
| 124 | 4 | Reserved, must be zero |
| 128 | variable | Byte-payload contents |

The semantic order tag equals the receive tag; it is stored once. Model IDs need
not equal envelope routing IDs, which can address a worker or coordinator.
Likewise the model effect counter and envelope frame sequence are distinct:
control frames share the latter stream. Brokers must preserve both. These
fields do not serialize process-local runtime pointers or invent a new event at
each routing hop.

For scalars the byte length is zero. Boolean bits are 0 or 1. Integers carry
signed 64-bit two’s-complement representation. Floats carry IEEE binary32/binary64 bits, converted
to network byte order; binary32 uses the low 32 bits of the scalar field and
requires zero upper bits. NaN/infinity are rejected; negative zero survives.
For bytes the scalar field is zero and the length must exactly match the frame's
remaining payload. The envelope payload limit includes the 128-byte record.
Provisional flags/trial IDs are rejected, not interpreted as committed work.

Pack copies data. An unpacked event's byte pointer borrows its frame's lifetime;
retain or copy the frame/data before handing it to a longer-lived service.
Unpack zeroes its output on error. No payload decoder authorizes a grant,
applies a bound, deduplicates input, or checks a model ID against a plan. Those
are coordinator/worker state-machine duties. Batched effects, registration,
initialization and failure-message payloads remain to be added; their envelope
categories alone are not implemented worker support.

The `wire_records` test uses byte-fragmented encode/decode for all these schemas,
checks exact time/microstep and identity preservation, scalar bit patterns and
byte payloads, and rejects malformed lengths, enums, watermarks, tags and
nonfinite data. The native TCP test now uses typed records for request 42:
10 ms desired, 8 ms allowed, 7.3 ms actually reported. It still tests transport
rather than claiming a simulator executed that advance.

## Native forwarding brokers

Installed `tempo/broker.h` provides a native broker entry point independent of
any numerical/event director. Bind connected stream descriptors, declare stable
destination-to-peer routes, then call `tempo_broker_start` to freeze and sort
those routes. Progress uses indexed peers and binary route lookup; names are
for diagnostics. The API accepts at most 65,536 peers and 1,048,576 routes, with
smaller explicit allocation limits in each broker configuration.

A root binds one coordinator peer; a child binds one parent. Other peers are
child brokers or workers. Every directly connected endpoint has an explicit
route; a child may forward unknown destinations toward its parent. An unknown
root destination or a route reflecting back to the incoming peer is an error.
Upstream worker/child traffic must address the authoritative coordinator. The
broker checks worker ownership and child-subtree origin routes, so participants
cannot bypass authority accounting just because they share a broker.

Forwarding transfers the existing immutable frame, without rebuilding its
payload, changing time, or replacing origin/sequence/coverage with hop-local
values. Older run epochs are discarded and counted; future epochs fail. A
broker deliberately preserves duplicate control frames: the coordinator's
request ledger, not network arrival order, must determine their meaning.

Each bounded progress unit flushes and receives one peer, rotating fairly.
A full outgoing queue pauses that input peer with at most one retained complete
frame. It never drops a simulation message to satisfy a queue budget. A frame
that can never fit the destination's payload/queue limit fails immediately.
Wire-peer budgets separately bound partial decode and output allocations.
Statistics report received/forwarded/stale counts and peak retained frames.

An empty SHUTDOWN frame addressed to the broker is accepted only from its
configured authority through the parent/coordinator link. It stops receiving
new work and completes after retained/output frames drain. The authority must
already have established run quiescence; queue emptiness is not proof of global
completion. EOF from a peer is expected only after its own shutdown was
forwarded. An unexpected disconnect fails the run with broker/endpoint/operation
details. Destruction closes all successfully transferred descriptors, including
after partial setup or failure. No broker grants time, reconnects, or advances
simulated time on a timeout.

```sh
.venv/bin/meson test -C build broker --print-errorlogs
```

The test compares one root with a root plus two children, with two native worker
processes in both deployments. All edges are real loopback TCP streams. Tiny
5–9-byte broker/worker IO budgets, short deterministic host delays and 320-byte
outgoing queues exercise fragmentation and backpressure. Two equal-valued
occurrences per worker survive separately with the same IDs, tags, semantic
keys and payloads through either topology. Every effect goes through the parent
test authority before being returned to its worker; REACHED coverage follows
the earlier effects. Repeated time requests are forwarded unchanged and the
fixture authority issues only one grant. A stale-epoch request never reaches it.
Shutdown drains traffic and every child process is reaped.

Focused negative cases check unexpected EOF, a future epoch, unknown routing,
worker-to-worker bypass, an impossible destination queue limit, and a spoofed
origin. They require a sticky named failure rather than a stall or fabricated
grant. These tests prove the routing/transport layer, not yet a distributed
Tempo participant run. The worker and authority bodies are native protocol
fixtures, not the reusable adapter execution and coordinator state machines
required for the remainder of M5. Multi-host deployment is still untested.

### Request completion ledger

`tempo/request_ledger.h` provides authority-side correlation for one admitted
worker's request/effect/completion stream. It uses the common receive-prefix
service. It does not choose grants, advance clocks, infer bounds, or route model
effects. The coordinator must obtain a valid grant from runtime coordination
before recording it with `authorize`, and validate/apply a ready result before
calling `accept`.

The current operation-stream profile starts its sequence at 1 and accepts
TIME_REQUEST, EVENT, OUTPUT_BATCH and REACHED. Registration, initialization and other control
state machines are not yet integrated with this ledger. One request is active
at a time; IDs increase after acceptance. A pending request cannot authorize
work until its preceding frame prefix is registered. An effect must follow its
request and precede the completion in original stream order. Reached tags must
lie within the issued grant and cannot precede any reported production tag.

Effect receipt is two-phase: `prepare_effect` validates and owns a frame copy;
its returned payload borrows that copy. The caller registers the occurrence
with runtime routing, then calls `registered`. Only the latter advances receipt
coverage. REACHED may arrive first through a different path, but remains pending
until every covered frame is registered. This prevents a completion from hiding
an earlier input. The tests preserve desired 10 ms, granted 8 ms and actually
reached 7.3 ms as separate records.

Exact frame copies detect conflicting duplicates. Limits bound both record
count and retained serialized bytes (the separately bounded record array is
allocated at creation). Exhaustion fails explicitly rather than dropping
receipts. `retire` requires independently established transport retirement,
not merely a request completion; correlation and the latest effect tag/sequence
survive reclamation. Old epochs and requests cannot complete current work.
Reset requires a strictly larger epoch and does not reset model state itself.
`free` releases all retained frames. Callback/routing failure must abort the
session or leave the prepared receipt unregistered; it must never acknowledge
an effect that the runtime did not accept.

`meson test -C build request_ledger --print-errorlogs` checks delayed covered
data, duplicate registration, overshoot, conflicting completion, effects outside
completion coverage, stale requests/epochs, explicit retirement and resource
failure. This is additional M5 protocol evidence, not yet a distributed simulator
run or a finished authoritative worker coordinator.

### Native participant executor

`tempo/worker.h` now hosts an unchanged native leaf adapter outside a local
scheduler. `tempo_worker_start`, `event` and `advance` invoke its native callbacks;
input slots and byte buffers are owned by the executor. `advance` accepts an
already authorized grant and reports the actual reached tag, phase and reason.
It checks step constraints, early-return capability, overshoot, emitted production
tags and timer overruns. It never derives a safe grant from an empty local queue.

An adapter's opaque context host now dispatches `tempo_emit` and
`tempo_schedule[_at]` to the host's native services. The context ABI is unchanged.
Local runtimes retain their existing routing/identity behavior. A worker instead
captures owned copies of the adapter's emission/timer operations in call order.
These are not routed event records: the authority applies connection delays and
assigns event identities/causes exactly once when registering them through its
normal runtime services. EMIT retains the production tag; TIMER retains both
explicit tags. This also avoids inventing a delay or microstep for the worker
placement itself.

A completed callback's effects remain private until its result passes validation.
The caller must register all effects or transfer them to durable ordered transport
before acknowledging the operation. Another callback returns WAITING while that
acknowledgement is outstanding, including for an operation with zero effects.
Effects from failed callbacks are never exposed. Retained effect count and bytes
have explicit limits; failure remains terminal and destruction frees all storage.
An ignored emission error poisons the executor as it does the local runtime.

The initial profile executes exact event reactions and conservative advancement
of leaf adapters. Sampled/legacy routes touching the worker, composite directors,
periodic activation and optimistic grants are rejected. Restoration, algebraic
evaluation and reset capabilities are withheld from the projected worker profile;
the underlying adapter having those callbacks does not enable their transport.
Bounds and next-activity queries are available only after preceding effects have
been acknowledged. Session epoch/request deduplication must precede executor
calls; the executor does not treat duplicate frames as new model occurrences.
A reset run currently needs a fresh executor/adapter instance.

`meson test -C build worker --print-errorlogs` compares the unchanged leaf adapter
running directly and through a test authority bridge. Both use the existing
conservative policy and grant/routing services. All three source/integrator delay
cases run in both registration orders. Byte/timer tests check copied payload
ownership, two equal occurrences, ordered reactions, initialization failure and
exactly-once destruction. Invalid grant/overshoot/ignored emission cases fail.
This bridge is local test code: socket session dispatch, admission schemas and
the reusable authoritative coordinator are still pending M5 integration. The
existing broker process test remains a protocol fixture, not this simulator run.


### Worker output batch payload

`tempo/worker_wire.h` defines OUTPUT_BATCH for native captured operations. It
uses an 8-byte header: unsigned count at offset 0, four reserved zero bytes at
4. Each operation has the following 56-byte header, followed immediately by
its byte payload. All integers use network byte order; no C pointers or padding
are transmitted.

| Offset | Width | Field |
| --- | --- | --- |
| 0 | 4 | Kind: EMIT=1 or TIMER=2 |
| 4 | 4 | Local output/input port respectively |
| 8 | 8+4 | Production nanoseconds and microstep |
| 20 | 8+4 | Receive nanoseconds and microstep |
| 32 | 4 | Payload type |
| 36 | 4 | Byte payload length |
| 40 | 8 | Canonical scalar bits, zero for byte payloads |
| 48 | 8 | Reserved zero |
| 56 | length | Owned byte payload on encode; borrowed on decode |

EMIT's receive tag must equal production: no modeled connection has yet been
applied. TIMER preserves its explicit receive tag, which cannot precede
production. An initialization timer may use equal tags; the execution/session
context enforces the stronger subsequent-callback rule. Each envelope has a
nonzero operation request ID. Zero-count batches explicitly represent an
operation with no effects. Count, frame size and scalar encoding are checked
before a view is exposed; malformed later records invalidate the entire batch.
Scalars share the EVENT codec's validation, including finite floats, exact
integer bits and preserved floating-point negative zero.

Decode owns a bounded offset index and borrows the immutable frame. Indexed
reads are constant-time; callers free the index before the frame. No record
owns a process-local pointer received from the wire. Pack copies all bytes;
count/payload limits cause errors, never truncation.

The authority request ledger can prepare a whole batch against its recorded
grant and any already arrived REACHED boundary. It owns a frame copy and returns
a caller-owned index borrowing that copy. The caller registers each operation
in order, then acknowledges the frame sequence only after all succeed. A partial
publication failure must abort or retain an explicit continuation; replaying an
already published prefix would duplicate events. REACHED stays pending until
this registration completes. These APIs cover advancement output; initialization
and event-session correlation remain separate pending session integration.

`worker_wire` tests golden bytes, single-byte fragmentation, all payload types,
equal occurrences, empty batches, malformed final records, length/count limits,
nonfinite data and completion arriving before a batch. The native worker timing
test now encodes/decodes its captured effects before authority registration and
still checks all three delays in both registration orders. This is wire-format
and local-authority evidence; a full distributed simulator run is not yet claimed.
