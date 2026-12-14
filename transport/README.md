# Native process transport

The native framing and reliable-stream layer is implemented in
`src/transport/wire.c`, exposed by installed `tempo/wire.h`. It executes entirely
in C. Linux sockets are the first supported IO profile. Python/CFFI can construct
configuration or inspect a frame; no Python callback participates in IO.

The authoritative coordinator, native participant worker, broker routing and
run-state validation are the next M5 increment. A working frame codec is not a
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
checks belong above this layer. In particular, it does not authorize a grant,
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
distinct payload values (requested 10, granted 8, reached 7). The parent reaps
the worker, including bounded error cleanup. These numbers test framing only;
they do not claim a simulator ran or that a coordinator validated the grant.
Only one host and loopback TCP were exercised; no multi-host run is claimed.
