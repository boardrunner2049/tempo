# Native hybrid execution

Select `tempo_hybrid_policy()` with `tempo_hybrid_config_t`. Its nested
numerical configuration selects Jacobi or Gauss–Seidel, optional fixed-point
iteration, and fixed or step-doubling control. The local profile includes retained numerical/hybrid child directors through
the [composite boundary contracts](composition.md). Initial external exact ingress
is registered before execution; routed parent ingress is retained by the child
ledger. Uncontrolled live ingress and distributed numerical coupling remain
unsupported without their own closure contracts.

## Participant contract

Every participant must provide complete restoration and staged effects.
Continuous participants additionally declare variable stepping, pre-event
stopping, and `TEMPO_FEATURE_BOUNDARY_EVENTS`, with a `boundary` callback.
Pure event participants use the complete registered-work contract and do not
receive fabricated continuous advance calls. Sampled connections require
constant-input support; the initial numerical resolver accepts zero-delay
floating samples. Exact connections retain their physical delays and require
event reactions at their destinations. Required periodic rates are rejected:
this director does not silently replace the periodic activation contract.

Boundary discovery registers all currently due autonomous work without
integrating, consuming events, changing modes, or modifying output values or
generations. It may update fully restorable registration markers. Repeated
discovery must not duplicate an unconsumed occurrence. An adapter that has no
autonomous events implements an empty callback and promises that completeness.
This declaration is stronger than reporting a currently known next timer.

The runtime binds current sampled inputs before discovery. All participants
must finish discovery at a common physical time before exact dispatch can
close that boundary. Each reaction reopens discovery, so a mode transition
can produce another event at the same physical time. Causal microsteps and
the existing bounded event-cycle guard apply. Output mutation during discovery
and a newly registered event preceding already committed event order are
contract failures.

## Early boundaries and private trials

The director caps intervals at queued exact events. Hidden internal boundaries
must be reported through actual early return and timestamped effects.
`tempo_schedule_at` allows an adapter to identify the actual production tag
inside its grant. Its receive tag must follow production under the ordinary
causality rules. The callback still reports its actual reached time.

If a participant or staged effect reveals an earlier boundary, all work in
the attempted region is restored, including an enclosing adaptive trial.
The shorter interval is recomputed and the effect redetected. Rejected effects
never escape private storage. After acceptance, the director obtains the
pre-event continuous state, closes discovery, delivers exact reactions, and
then resumes numerical evolution. A zero-time return is handled by restored
boundary discovery, never by calling advance with zero duration. Failure to
rediscover the event is a diagnosed contract error. Localization retries are
bounded by `max_boundary_retries` and identify the offending participant.

Fixed-point iterations compare their exact effect histories as well as numeric
residuals. Step doubling retains an owned coarse effect view and compares it
with the refined history before accepting the error estimate. These views
survive restoration; they preserve occurrences, payloads, semantic order,
production/receive tags and causal identity, while excluding replacement
transmission IDs. Changed histories fail after restoration rather than being
accepted because endpoints happen to agree. Both view payloads and checkpoint
tokens are released on acceptance, rejection, reset and destruction.

Each progress call respects its callback budget, including discovery and
reactions. Requested, granted and reached diagnostics remain distinct even
when an attempt is discarded. The half-open convention applies: continuous
state may reach `end`, but events at `end` remain unexecuted. Boundary times
must satisfy participant resolution; adaptive halves must also be positive
and integer-representable. An incompatible boundary is diagnosed, not rounded.

## Evidence and commands

```sh
.venv/bin/meson test -C build hybrid --print-errorlogs
build/examples/native_hybrid
build/examples/native_hybrid --adaptive
```

The example asserts `x(1 s)=0.7` after exactly one input event at `0.3 s`.
`tests/test_hybrid.c` also checks same-time causal mode changes, hidden early
return with all three original causality delays and both registration orders,
fixed/adaptive and iterative execution, registered sources, initial zero-time
discovery, reset/replay, rejected effects, changed trial histories, capability
rejection, overshoot, discovery mutation and bounded localization failures.
Grant/reached observations prove the early time is not rewritten to the grant.
These tests use native fixtures; they do not claim real FMU or firmware evidence.
