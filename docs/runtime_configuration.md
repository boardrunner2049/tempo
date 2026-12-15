# V2 native configuration profile

A file with `[runtime]` selects V2. Existing `[simulation]` files retain the
legacy API and its compatibility behavior. `tempo.config.from_dict(mapping)`
and `tempo.config.load_toml(path)` construct the same `RuntimeSimulation`; no
Python callbacks execute in the run. Use a context manager to free runtimes,
then compiled plans. Configuration is copied. Compilation binds actual native
capabilities and validates the selected policy before advancing anything.

```python
from tempo.config import load_toml
with load_toml("examples/runtime/numerical.toml") as simulation:
    print(simulation.compile().describe())
    simulation.run()
    print(simulation.output("A"), simulation.output("B"))
```

```sh
tempo-run examples/runtime/numerical.toml --explain
tempo-run examples/runtime/hybrid.toml --stats --trace hybrid.json
tempo-run examples/runtime/optimistic.toml --stats
```

The numerical example converges to `(8/3,10/3)`; the hybrid example reaches
`x=0.7` at 1 s after one event at 0.3 s. Periodic A/B count 8/2 activations over
`[0,8ms)`. The event example preserves two equal emitted values at `(1ms,1)`.
The optimistic example holds earlier input while provisional work executes,
then rolls back; its committed records match conservative execution. These
examples exercise the same native reference participants under compatible
policies. The exact B/C/D assignment cascade remains in `test_timewarp.c`.

## Settings and supported combinations

One root `[[regions]]` is accepted per director. Composite participants recursively
contain their own composition and local root region; the graph is not flattened.
`execution` is `event`, `time_stepped`, `hybrid` or `periodic`. Numerical regions
select `coupling = "jacobi" | "gauss_seidel"`, `iteration = "none" | "fixed_point"`,
and `step_control = "fixed" | "step_doubling"` independently. `order` must be an
explicit permutation when supplied; the default is declaration order. `step`,
`min_step`, `max_step`, `max_retries`, fixed-point iteration/tolerance and separate
error-estimate tolerance fields map directly to the native director. `algebraic`
uses the distinct same-time evaluation interface and requires fixed-point iteration.

`[coordination].mode` selects `registered_events` (complete-registration event
reference), `conservative` (default), or `optimistic` (local or coordinator-driven distributed Time Warp). The latter
two event modes use native bounds/grants or state/history services respectively.
Numerical/hybrid execution requires conservative mode and complete restoration;
no mixed optimistic numerical boundary is implied. Conservative event settings
are `window` and `stall_limit`. Optimistic settings include `max_records`,
`max_frames`, `max_bytes`, `max_lead`, `forward_batch`, `order` in the region,
and deterministic transport delay/duplicate options shown in the example.
Delay `turns` counts host dispatch operations, never simulated time.

`[deployment].transport` selects `in_process` or the native `tcp`
profile described below. Director hierarchy and broker topology are independent. Multiple root regions in one director and undeclared adapter types are rejected
here rather than flattened or replaced. Numerical and composite
process boundaries remain rejected. Event-only optimistic workers use profile 3. Native FMI declarations
are supported below; the FastDyn-owned adapter retains its separate setup path. See [distributed Time Warp](distributed_timewarp.md) for commitment and limits. The supported combinations are listed in the support matrix.

`[runtime]` defines `start_time`, required `end_time`, `time_unit="ns"`, work,
microstep, pending-message and payload limits. Durations are strings or integer
nanoseconds. Exact events and ticks use `[start,end)`; continuous state can reach
end. `run(until=...)` uses a temporary public runtime ceiling and can return
unfinished. Reset reproduces initial registered input; it retains a configured
execution ceiling as the native API specifies. Algebraic runs retain their
physical start time even when the solve finishes.

## Native reference participants and ports

`type` is `integrator`, `algebraic` or `counter`. Every model has Float64 inputs
`in` (sampled) and `command` (exact event), and Float64 output `out`. Ports are
part of the fixed model profile; a configuration cannot redefine their types.
Model settings are finite `initial` (default 0), `gain` (1) and `bias` (0).

| Model | Native behavior |
|---|---|
| integrator | `x += seconds * (gain*(in + held_command) + bias)`; command events replace the held command at the exact boundary |
| algebraic | `out = bias + gain*in`; reevaluation changes only the candidate output |
| counter | An event adds `gain*payload+bias`; a periodic tick adds `gain*(1+in)+bias` |

Counter `emit_events=true` emits one occurrence per event/tick. Normal sampled
output publication never synthesizes events. The integrator has no hidden state
events. Counter autonomous work is fully registered by runtime inputs/activations.
Snapshots contain only `x`, held command and model time; the runtime separately
restores values and logical emission counters and retains inbound knowledge.
No nondeterminism, host I/O, opaque snapshot pointers or hidden timers exist.
State tokens are freed by release callbacks; successful bind transfers instance
destruction to the runtime. Public construction is in `tempo/reference.h`.

Every `[[connections]]` requires `from`, `to`, `kind` and explicit physical
`delay`. Sampled routes require `sampling="constant"` and target `in`; exact
routes forbid a sampling rule and target `command`. No conversion is inferred.
Delayed sampled signals are rejected by the native numerical/periodic profile
until signal-history resolution is implemented. Exact input records in
`[[events]]` supply `to`, `time`, optional `microstep` and `value` before start.
Every occurrence is retained, including equal values.

For periodic execution each participant supplies `period` and optional `phase`;
simultaneous inputs sample before the instant (`sample_phase="before_instant"`).
Initialization is separate from the first activation. Cross-rate sampled routes
must explicitly request constant holding.

## Results and diagnostics

`output(name)`, `stats`, `finished` and `now` inspect native results. `--explain`
shows policy, interval, capabilities, bounds, topology and physical delays.
Unknown or inapplicable settings fail with their configuration location.
`committed_events` copies normalized accepted event records; it excludes canceled
attempts and does not expose transport-instance IDs as semantic identities.

`[trace] enabled=true` enables diagnostic storage with optional bounded `capacity`.
V2 `--trace` writes JSON schema `tempo-runtime-v2`, with separate diagnostics,
committed events, half-open interval metadata and explicit dropped diagnostic
count. It is not the legacy binary trace format. `--dump-trace` prints diagnostic
records. Trial/instance fields identify provisional work; dropped diagnostics
never drop simulation messages. Trace-on/off and reset/repeat equivalence are
checked by the normal Python suite.


## Nested directors

`examples/runtime/nested.toml` configures a hybrid parent with a local hybrid
plant director using 0.1 s steps, plus an independent integrator. A parent input
at 0.3 s maps to the plant's child input unchanged; results at 1 s are plant=0.7,
z=1.2. Native runtime delegation and scope restoration execute the hierarchy.

A `type="composite"` participant declares `composition` (a nested configuration),
`inputs` (parent name to `{child="participant.port", kind="event"|"sampled"}`),
and `outputs` (parent name to `"participant.port"`). Boundary ports are Float64
in this initial surface. Every declared boundary maps explicitly. Child start/end
must match its parent; steps, coupling and local policy remain independently
configured. Depth is limited to 64 directors, matching native resource limits.
`max_progress_calls` bounds a child's work while satisfying one enclosing grant.

Registered-event child directors use the event-composite profile; numerical
children use sampled composition; hybrid children use the declared mixed
boundary profile. Native validation rejects incompatible boundaries, missing
restoration and speculative child commitment. Periodic child composition remains
unsupported by the current native boundary profile. An event child must select
`coordination.mode="registered_events"`; a forwarding broker is not a director.
Native input-kind checks apply at every mapped boundary. Unconnected sampled
hybrid boundary inputs still require explicit held-input binding through the
native API; this surface does not invent initial signal history.

Children transfer runtime ownership to the native composite only on successful
binding. Python retains their immutable plans and policy configuration through
parent destruction, then releases plans recursively. Reset delegates through the
native tree. Ten-level event equivalence/reset and unequal input port index
mapping are tested, including child port 1 mapped to parent port 0.

## Native FMI declarations

With the optional FMI library built, run `examples/runtime/fmi.toml`. It uses
the repository fixture and reaches `plant.x=0.7` at 1 s with one exact internal
boundary at 0.3 s. Use `simulation.output("plant", "x")` to inspect it. The
`directory` is an extracted FMU, resolved relative to the TOML file (relative
to the working directory for a Python dictionary). XML parsing, host-binary
selection, port creation, FMI state transitions and every DoStep call remain
inside `libtempo_fmi`. The control plane does not duplicate an FMI stepping loop.

`type="fmi3"` accepts `directory`, explicit `replay_safe` assurance,
`max_event_iterations`, `checkpoint_budget` and `time_tolerance_ns`. The native
adapter declares the exact XML input/output names and their types. Scalar
Float64 FMU inputs are sampled; the private INT64 `__fmi_event` input is reserved
for native boundary processing and cannot be injected or connected by this
configuration. `replay_safe` defaults false; the numerical/hybrid capability
check rejects missing complete restoration. It is an assertion about a known
model's behavior, not a way to manufacture missing FMU state support.

`TEMPO_FMI_LIB` explicitly selects the optional shared library. Otherwise the
loader tries alongside `TEMPO_LIB`, its build's `adapters/fmi/`, and the platform
loader path. A missing library is a setup error; core tests/builds still work
without it. Instance errors append the adapter's own diagnostic, including an
observed time outside its grant. Runtime ownership and opaque FMU checkpoint
release follow the native API. Reset, serialization and arbitrary event inputs
are not advertised by the initial FMU profile. Numerical/hybrid composite
boundaries use the same native restoration checks as reference models.


## Native process deployment

`examples/runtime/process.toml` launches a root broker, two child brokers and
two worker processes over reliable loopback TCP. The authoritative conservative
director remains in the parent. It receives every effect before applying covered
progress. The source emits at 0.3 s; the remote integrator consumes it at that
physical time and reaches x=0.7 at 1 s. `io_budget=7` deliberately fragments IO;
it does not change simulated time. One-root and hierarchical runs have identical
normalized committed traces. Only loopback deployment was tested here.

`[[deployment.brokers]]` gives unique names and optional parent names. Exactly one
root, no cycles and at most 64 levels/256 brokers are permitted. The
`[deployment.workers]` table assigns participant names to brokers; omitted entries
use the root. All reference counter/integrator leaves become workers in this
profile. Real-adapter and composite worker configuration remains unavailable;
worker-session protocol support does not imply every adapter can cross it.
`execution="event"` may use registered-event or conservative coordination;
advancing leaves require conservative coordination. Optimistic coordination supports restorable registered event-only leaves
(reference counters in this configuration factory). Periodic/numerical process
execution is rejected before launch, as are sampled remote routes.

Python allocates connected sockets, writes a private setup manifest, launches
processes, binds the native authority and later reaps processes. Every endpoint
calls a single native `tempo_broker_run` or `tempo_worker_session_run`; these loops
call bounded native progress operations and maintain a host-only idle watchdog.
No Python callback, poll loop or message handler runs per event/grant. Worker
initialization reuses the same native reference adapter as in-process execution.
Optional unused operations are withheld by the worker profile; required periods
are still rejected. The reference integrator declares no exact output production
because it never emits events; sampled candidates remain numerical exchange.

`timeout_ms` is a wall-clock failure timeout (default 10000), never lookahead.
`work_budget`, `io_budget`, `max_payload`, `max_effects`, `max_receipts`,
`max_receipt_bytes` and `max_queued_bytes` bound protocol work/storage. An explicit
positive uint64 `epoch` can be supplied; otherwise each fresh deployment receives
a new opaque run identity. Epochs and broker IDs do not enter semantic ordering.
Transport identity is separate from participant ID and modeled delay.

Completion runs the native shutdown protocol: account for outputs and outstanding
operations, shut down workers, then child brokers before their parents. Process
exit is checked and every child reaped. A failed run closes the authority stream,
terminates remaining process groups and reaps them; endpoint/operation errors and
child diagnostics are retained in the raised exception. Reset is unavailable;
create a fresh run/epoch. `--explain` initializes capabilities but performs no
simulation work, then tears down its processes on context exit. Aggregated
`transport_*` counters count broker hops, not unique producer messages. Raw
native request/coverage behavior remains tested by the separate protocol suite.

## Downstream native adapter packages

`[runtime] plugins=["package.module"]` imports explicitly selected setup modules.
A downstream package calls `tempo.native.register_native_participant_type` once.
Its factory receives a copied participant entry and the original configuration
source path (also inside a nested composition), validates all adapter-specific
keys, and returns `NativeParticipant(inputs, outputs, create)`. Port maps are
copied/read-only. `NativePort` declares type, event/sampled input semantics and
byte capacity. `create` runs once at compilation and returns `NativeInstance`
with the compiled descriptor, instance pointer, unbound-release operation,
optional post-failure diagnostic and library/configuration keepalive references.
Factories, release and diagnostics are setup/cleanup operations only. Runtime
vtable callbacks must be compiled native functions; `ffi.callback`/Python event
or advance functions are not supported by this extension contract.

`tempo.native.ffi` and `lib` are the shared ABI-mode types/public library for
package-owned constructor declarations. A successful bind transfers exactly one
native destruction to the runtime. A failed bind invokes the instance's unbound
release operation once. Library references remain live through runtime
shutdown; they are released only afterward. No simulator-specific scheduling
branch is introduced. Registered packages cannot replace built-in types.

The FastDyn-owned `fastdyn.tempo` plugin is supplied in the
[integration delivery patches](../integrations/fastdyn/README.md). It can launch and own a paused guest, or explicitly attach to an existing
QMP socket, through FastDyn's native adapter. Its TOML
profile and live reproduction command live in FastDyn's `docs/TempoNative.md`.
FastDyn remains optional, and no QEMU implementation or repeated control loop
is copied into Tempo. External native adapters are currently local; the explicit
reference-worker transport profile rejects them until their deployment profile
is supplied.

Configured events use the declared input type: BOOL requires a boolean, INT64 a
signed integer, floating values must be finite/in range, and byte values use
hexadecimal text. Runtime payload/capacity limits remain authoritative. Typed
committed records contain semantic participant ranks, source/destination ports,
production/receive tags, ordering key, payload type/value and nullable causal
parent record index. Transport instance IDs are excluded from this semantic view.


V2 trace JSON includes per-director `regions` metadata and scope-qualified child
diagnostics. An omitted child `[trace]` inherits the parent capacity; an explicit
child table overrides it. `diagnostic_dropped` is the sum over exported regions,
with per-region counters retained. Exact committed records are unchanged.
See [the diagnostic field contract](observability.md#grant-justification-and-director-identity)
for bound coverage, grant dependencies, phases, stop reasons and semantic IDs.

## Large configurations and managed simulator lifecycle

Participants, connections and initial events can carry `count = N` (1..10000).
Expansion happens before validation and native compilation. String values in a
counted entry replace `{index}` with each zero-based index; participant names
must contain it when count exceeds one. Sections are limited to 10000 expanded
entries. Omit count for ordinary unchanged declarations. Expanded instances
retain separate native state; FMI adapter library discovery is shared, not FMU
instances. Do not nest a counted template using the same placeholder inside a
counted composite; use explicit inner names/configuration instead.

The downstream FastDyn plugin now supports managed `launch.machine` tables or a
`launch.configuration` path. It creates and owns the guests; no manual QMP
startup is needed. `library` optionally specifies the native adapter library
relative to the experiment. Existing `qmp_socket` attachment remains available.
See the [single-file fleet example](../integrations/fastdyn/fleet/README.md) for
200 FMUs/20 guests, path isolation, shutdown and logging semantics. These launch
settings do not expand the adapter's supported simulator coupling capabilities.

A setup-created `NativeInstance` may provide `shutdown`, an idempotently invoked
cleanup-only callback. Runtime completion/failure and context exit stop owned
processes; partial runs retain them. Native destruction still owns participant
state. On failed binding, `release` frees unbound native state before shutdown.
No shutdown/factory callback executes per communication step or event.
