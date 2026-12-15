# Implemented runtime profiles

This matrix describes V2 (`tempo/runtime.h`), not the legacy scalar-slot scheduler.
“Rejected” means setup/capability validation prevents using that combination.
All execution callbacks are native. The Python/TOML surface configures the same
public runtime; examples below run with `tempo-run examples/runtime/NAME.toml`.
Every row is exercised by the normal suite; real adapters have separate integration
commands. [Acceptance evidence](acceptance.md) maps the assignment IDs to tests.

| Policy family | Local execution | Process transport | Semantic hierarchy | Restoration requirement | Participant contract | Evidence |
|---|---|---|---|---|---|---|
| Registered exact events | Implemented | Implemented, authoritative event coordinator and native workers | Registered-event directors, up to 64 levels | None unless enclosing region restores | Event reactions; all autonomous work registered | `runtime`, `event_composition`, `process`; `events.toml` |
| Conservative | Implemented, replaceable bounds, open/closed endpoints and coverage | Implemented, root plus child forwarding brokers, one authority | Registered-event children; continuous/hybrid children rejected | None; grants irrevocable | Valid output bounds and exact pre-event stopping, or complete registered work | `coordination`, `worker_session`, `process`; `process.toml` |
| Fixed-step Jacobi / Gauss–Seidel | Implemented, constant interval input, explicit GS order | Rejected | Sampled numerical children with independent local directors | Complete region restoration in this initial profile, including noniterative intervals | Variable step, constant approximation; fixed-state evaluation separately declared | `numerical`, `composition`; `numerical.toml` |
| Iterative Jacobi / Gauss–Seidel | Implemented, normalized residual and bounded iteration | Rejected | Restorable numerical children | Complete region restoration | Above, plus complete state and staged effects | `numerical` arithmetic/nonconvergence/private-effects tests; `native_composition` |
| Same-time algebraic solve | Implemented, no clock advancement | Rejected | Within supported numerical region | Complete region restoration; fixed model state and designated candidate outputs only | Explicit evaluate operation, never zero-duration advance | `numerical: algebraic_loop` |
| Periodic / multiple rates | Implemented, integer phase/ticks, before-instant holding | Rejected | Periodic composite director rejected | None; director scope restoration unsupported | Periodic callback, explicit cross-rate sampling; event callback if exact events occur between ticks | `periodic`; `periodic.toml` |
| Adaptive step doubling | Implemented with all numerical sweep variants | Rejected | Restorable numerical children | Complete region restoration | Numeric outputs and supported trial semantics; event boundary handled separately | `numerical`, `limits`; decreasing-step measurements |
| Hybrid | Implemented, exact event splitting and same-time reactions | Rejected as a coupled numerical policy; conservative remote leaves can honor exact input boundaries | Hybrid/numerical children with boundary mapping and region state | Complete restoration for interruptible trials | Exact event and pre-event boundary discovery, constant-input advancement | `hybrid`, `test_runtime_config.py`; `hybrid.toml`, `nested.toml` |
| Time Warp | Implemented, multiple LPs, real provisional work, aggressive cancellation and GVT | Coordinator-driven event LP workers with acknowledged global commitment; concurrent autonomous worker run-ahead rejected | Optimistic composite/mixed conservative boundary rejected | Complete replayable state per LP; staged external effects | Registered event work; no unbuffered irreversible I/O | `timewarp`, `speculation`, `results`, `distributed_timewarp`; `optimistic.toml`, `distributed_optimistic.toml` |
| External policy | Implemented through installed public headers/shared library | Only if policy explicitly supports worker operations | Example supports registered-event children | Example does not claim restoration | Unchanged event-capable participants; public grant/event services | `external_policy_installed`, `examples/external_policy/` |

## Adapter and deployment limits

- `adapters/reference/` supplies the same native counter/integrator/algebraic
  implementations across compatible policies, with complete fixture checkpoints.
- [FMI](../adapters/fmi/README.md): native scalar Float64 FMI 3 CS; initialization,
  positive stepping, actual short returns, event mode, optional complete FMU state.
  Replay assurance is explicit. Arrays, algebraic evaluation, serialization and
  reset are rejected. The repository fixture and external Reference-FMUs v0.0.39
  Dahlquist are exercised. `fmi.toml` uses the reproducibly built local FMU.
- [FastDyn](../integrations/fastdyn/README.md): downstream native adapter, exact
  observed deadline/STOP, budget replacement, source-only conservative profile.
  No GPIO input coupling, full firmware restoration or optimistic firmware claim.
  Instruction-count virtual time is not a hardware-cycle model.
- TCP workers/brokers have been tested on **one Linux host over loopback**, with
  fragmentation, delayed effects, worker death and clean reaping. No two-host
  infrastructure was available. Broker and director trees remain independent.
  Python's deployment surface launches reference leaf adapters; the public native
  worker API accepts other compatible native adapters.
- Delayed numerical sample history, interpolation, implicit event/sample
  conversion and arbitrary director combinations are rejected. Exact event
  physical delay is implemented; it is never replaced by quantum or host latency.
- Scope/receipt memory, event payloads, trial depth, microsteps and speculative
  work have explicit limits. Exceeding a correctness-critical limit fails the run;
  it does not discard simulation messages or force commitment.

See [configuration](runtime_configuration.md), [ownership/API](runtime_api.md),
[transport](../transport/README.md) and [measurements](benchmarks.md).

## Managed fleet configuration

The FastDyn-owned setup plugin can now launch/reap guests from the experiment,
not only attach to prestarted sockets. A single-file 200-FMU/20-FastDyn example
and live verifier are in `integrations/fastdyn/fleet/`. Repeated declarations are
expanded before compilation. This extends setup/deployment ownership, not native
adapter capabilities: FastDyn remains source-only/nonrestorable, and unsupported
numerical/mixed/process boundaries in the table still fail validation.
