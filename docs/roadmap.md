# Runtime delivery and remaining work

The runtime assignment replaces the original phase roadmap. Its required local
policy families now have executable implementations, and conservative process
coordination has native worker/broker evidence. Use the [support matrix](support_matrix.md)
for compatible combinations, the [acceptance map](acceptance.md) for T01–T35,
and the [implementation inventory](runtime_inventory.md) for milestone history.

## Delivered profiles

- Versioned public adapter, policy, exchange, coordination and state interfaces;
  installed-header external policy compilation and Python/C layout checks.
- Exact event execution, conservative grants with open/closed bounds and producer
  coverage, checked logical tags, explicit sampled/event communication.
- Constant-input Jacobi and Gauss–Seidel, iterative interval restoration,
  fixed-state algebraic evaluation, adaptive step doubling, periodic rates and
  exact hybrid boundaries.
- Retained child directors, compiled boundary mappings and complete composite
  restoration for compatible children; hierarchy is not cosmetic flattening.
- Native stream framing, workers, an authoritative coordinator and root/child
  forwarding brokers. Python configures and launches; native code runs the loop.
- Single-process multiple-LP Time Warp with rollback, aggressive cancellation,
  held-message-aware GVT, committed sinks and bounded history/speculation.
- Native FMI 3 scalar Co-Simulation and a FastDyn-owned conservative adapter.
  Their capabilities and real integration commands are documented separately.
- Diagnostic and committed semantic traces, bounded-buffer loss reporting,
  nested policy context, grant justification and process stream provenance.
- Reproducible performance/fidelity scripts and raw measurements, including
  legacy benchmarks and real firmware coordination counters.

The earlier Python-driven firmware demonstrations remain historical examples;
only the [native downstream integration](../integrations/fastdyn/README.md)
provides evidence for this assignment's FastDyn contract. Firmware reset would
require complete emulator/device/budget restoration, not FMI serialization.

## Explicitly rejected combinations

Concurrent autonomous distributed Time Warp remains future work. The implemented
coordinator-driven event profile uses an all-worker commitment barrier; see
[distributed Time Warp](distributed_timewarp.md). Optimistic mixed boundaries
remain rejected and require a commitment-gated progress contract. Delayed numerical signal
history, interpolation and arbitrary director combinations also remain rejected.
The supported first numerical profile requires complete region restoration.
FastDyn's demonstrated source-only profile does not advertise firmware
restoration, GPIO input coupling or optimistic execution.

## Follow-up work

Two-host deployment should repeat the existing loopback protocol tests when
infrastructure is available. Additional FMU features and FastDyn device coupling
must extend adapter capabilities with observed evidence. Shared memory,
asynchronous trace export, richer visualizations, sparse setup graphs, schedule
specialization and causal slicing are optional future work. They do not replace
current correctness tests or justify changing modeled delay. No speedup or
historical overhead target is claimed by the current measurements.
