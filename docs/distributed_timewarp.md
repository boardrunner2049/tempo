# Coordinator-driven distributed Time Warp

Tempo supports event LPs in separate native worker processes, connected through
one root broker or a broker tree. The existing Time Warp policy performs real
provisional execution, rollback, aggressive cancellation and replay. Worker
profile 3 keeps actual model checkpoints in the process owning the adapter.
The authority retains input/cancellation ledgers and the complete transport
queue, including deliberately held positive and negative messages.

This is a serialized distributed implementation: only one remote model callback
is active globally. Workers cannot run ahead autonomously or send directly to
other workers. It provides process isolation and distributed commitment, not
parallel speedup. A decentralized concurrent implementation would need a different
in-flight accounting protocol; independently sampled worker clocks are insufficient.

## One configuration

Use `examples/runtime/distributed_optimistic.toml`. Its settings include:

```toml
[[regions]]
execution = "event"
[coordination]
mode = "optimistic"
[deployment]
transport = "tcp"
```

The complete example includes participants, connections, held initial input and
root/left/right brokers. The normal runner launches and reaps all processes:

```sh
tempo-run examples/runtime/distributed_optimistic.toml --stats --trace /tmp/distributed.json
.venv/bin/meson test -C build distributed_timewarp python --print-errorlogs
```

Python performs configuration, launching and cleanup only. Event execution,
checkpoint RPCs, cancellation, coverage checks and commitment run in C.
The TOML factory currently provides reference counter workers; the native API
accepts compatible separately provisioned event adapters without simulator-name
branches. FMI continuous stepping and FastDyn do not acquire restoration or
optimistic capabilities from this transport. Neither is enabled here.

## Global commitment protocol and proof boundary

1. A worker executes only an authority-issued atomic event callback. It returns
   every output operation, candidate slot and registered timer before READY.
   The authority accepts completion only after a contiguous producer sequence
   prefix covers those effects. Routing preserves origin, epoch and coverage.
2. Between callbacks, the authority completes rollback transitions and queues
   their anti-messages. The GVT candidate is the minimum of unfinished LP inputs
   and every queued/held positive or negative message, including duplicates.
   All autonomous work is registered there; external ingress is closed at start.
3. Before advancing commitment, the authority sends PREPARE(frontier) to **every**
   worker. Workers validate monotonicity, require idle state, freeze execution,
   and acknowledge the exact frontier under the current epoch/request ID.
4. After all PREPARE acknowledgments, the authority sends COMMIT(frontier) to
   every worker. Each records that same frontier and acknowledges it. Only after
   **all** decision acknowledgments may the history service expose records
   strictly below the frontier in global semantic order.

There can be no unaccounted model message in a worker or broker at this cut:
all prior callbacks completed with covered output prefixes, no callback is
active, and workers have no other event-production path. Remaining model traffic
is owned by the authority and included in its minimum. A held earlier message
therefore blocks commitment even if every worker has executed later work.
The synchronous callbacks plus covered completions are essential to this proof.
The barrier alone would not justify the same calculation for autonomous workers.

Anti-messages are processed through the authority's owned message queues. Their
receiver rollback issues a remote RESTORE RPC; there is no peer-to-peer negative
frame protocol. Replacement sends use new transmission identities. Receipt,
deduplication and cancellation knowledge stays outside restored model state.

## Checkpoints, ownership and failure

The worker snapshot owns its adapter token, input/output slots and byte buffers,
input provenance, reached tag and last semantic event. The authority snapshot
owns runtime clocks, logical emission counters and a proxy token naming that
worker snapshot. Transport IDs, request counters and the committed frontier
are never restored. SAVE returns a monotonic opaque integer token and retained
byte count, not pointers or serialized native structs. RELEASE frees it once;
worker destruction releases remaining tokens after failure or cancellation.

The earliest uncommitted event retains its base checkpoint even when the saved
clock precedes GVT. Restoring this base is permitted by the authority's history
service; executing a new event below the committed frontier is rejected.

`coordination.max_bytes` counts proxy and remote checkpoint bytes in global
history. Each worker also enforces `max_records`/`max_bytes`. Separate transport
receipt/queue budgets remain mandatory. Exhaustion fails without advancing GVT
or dropping needed history; no implicit receipt retirement is attempted.

Lost endpoints, malformed or mismatched replies, and timeouts abort the run.
If a barrier fails, that round publishes no new results. A partially applied
COMMIT is not retried as a recovered run: all processes are torn down. There is
no durable decision log, reconnect, crash recovery or partition availability.
Previously committed results remain committed. Reset requires a fresh run/epoch.
The supplied launcher uses loopback TCP; multi-host deployment was not tested.

## Evidence and exclusions

`distributed_timewarp` runs three native worker processes and a broker with
fragmented IO. It asserts provisional B/C/D = 1/1/2, then committed 11/11/22,
with sink 22 exactly once. Variants exercise anti-before-positive, duplicate
frames, reversed dispatch, delayed cancellations, held-message GVT, and rollback
after prefix reclamation. Worker snapshots must all be released. It also tests
commit mismatch/regression, prepared-state freezing, checkpoint budgets, and a
failed commitment hook exposing nothing.

`test_distributed_timewarp.py` compares local and TCP committed traces with root
and root/two-child topology, reverse dispatch, trace on/off, request-correlated
commit acknowledgments, worker death and history exhaustion with child cleanup.
Existing wire/session tests retain stale epoch/request, malformed length,
duplicate command and effect-coverage checks. The wire codec explicitly tests
provisional event round-trip and its rejection by the conservative EVENT type.

Numerical intervals, mixed conservative/optimistic regions, composites,
unbuffered irreversible outputs, live uncontrolled ingress, remote MODEL_RESULTS,
and autonomous concurrent worker execution remain rejected. Adapters must report
EVENT, REGISTERED_WORK, RESTORE_COMPLETE, REPLAYABLE and STAGED_EFFECTS and
implement complete save/restore/release. A callback pointer alone is insufficient.
