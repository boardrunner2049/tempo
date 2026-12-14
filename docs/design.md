# Runtime design contract

Tempo separates Python/TOML configuration from native execution. Configuration
compiles names, ports, connections, timing constraints and policy requirements
into indexed plans. Simulator-specific behavior belongs in adapters; the
dependency direction is FastDyn to Tempo.

Logical time is integer nanoseconds. Same-time ordering uses microsteps, never
an invented physical delay. Wall-clock time measures host performance only.
Observation must not introduce synchronization or change simulation results.

Conservative execution must account for both queued effects and effects not
yet produced. A request is not a grant; a prediction is not an output promise.
An open bound permits pre-event evolution to its endpoint but does not close
that endpoint's reactions. Restoration and numerical trial acceptance are
separate from irreversible commitment.

Exact events represent occurrences, including repeated equal payloads. Sampled
values represent a numerical approximation with sample time and interval
provenance. Output writes are candidates until runtime publication authorizes
visibility. Physical connection delay is independent of communication step.

The target architecture separates registry, exchange, coordination, policies,
state/history, composition, transport and observation. Public versioned
interfaces must allow independently compiled policies to use those services.
Policies may require only capabilities an adapter actually implements.

The runtime assignment's milestones include numerical coupling, hierarchy,
native process coordination, optimistic execution and real native adapters.
See [runtime_inventory.md](runtime_inventory.md) for implementation evidence
and gaps. Historical `S<number>` comments refer to an unavailable earlier
proposal and are not normative requirements. This document and the scheduling,
configuration and adapter documentation provide the repository's usable
explanations without requiring that proposal.
