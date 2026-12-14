# Periodic activation and multirate holding

The native `periodic` policy coordinates discrete participants whose autonomous
work is completely registered. It uses the public lazy-activation service in
`tempo/periodic.h` and the shared exact-event queue. It does not advance an
opaque continuous simulator between ticks; that combination requires a hybrid
director. No Python callback executes in the activation or event loop.

Select `tempo_periodic_policy()` with a versioned `tempo_periodic_config_t`.
Each `tempo_activation_t` identifies a compiled participant ID, a positive
integer nanosecond period and a phase smaller than that period. The configuration
and activation array are copied during setup. The participant advertises
`TEMPO_FEATURE_PERIODIC` and implements `activate(self, tag)`. Initialization
binds the context and establishes initial output values; it is not an
activation. An independent periodic component can have no ports and no exact
`event` callback.

## Time and progress

The kth activation is `phase + k * period`, relative to physical time zero.
`tempo_activation_time` checks multiplication/addition and rejects infinity or
wraparound. For a nonzero run start, the runtime chooses the first integer k
whose activation is at or after start. It registers only one pending tick per
active participant and adds the next after successful activation. A computed
future tick beyond the finite run end, including an unrepresentable future
product, closes that activation stream. It does not wrap back to time zero.

Ticks at `end` are unexecuted under `[start,end)`. All reference ticks have
microstep zero. Exact events retain their original physical times and
microsteps and share deterministic semantic ordering with the tick records.
A zero-delay event caused by a tick or another event receives a later microstep.
The runtime's existing microstep guard bounds a nonquiescent reaction cycle.

The policy progresses at most its supplied callback budget. Successful atomic
ticks are committed once and appear in semantic records with
`TEMPO_MESSAGE_ACTIVATION`; they have no destination input port. Diagnostics use
`TEMPO_OBS_ACTIVATION`. `activations` counts ticks, `events` counts exact input
reactions, and `committed` counts both. There is no rollback-history allocation
in this policy. Reset clears the old queues, restarts integer tick indices,
restores initial holding and allocates fresh transmission identities.

## Explicit sampling convention

Set `sample_phase=TEMPO_SAMPLE_BEFORE_INSTANT`. This is a required explicit
selection; other conventions are rejected. At each physical timestamp, the
runtime freezes source outputs **before any reactions at that instant**. All
participants ticking there sample that same generation. An exact event that
happens to sort before a tick at the same physical time can change discrete
state immediately, but its newly computed sampled output becomes eligible at
a later physical timestamp. Host order and registration order cannot change
this sampling convention.

At its tick, each destination latches the frozen values on its sampled
connections and holds them through the interval to its next tick (clipped at
end). The input view retains the original source sample tag, source generation,
and intended holding interval. Initially, source outputs established by
initialization are held from run start through the first destination tick.
This initial holding exists even when no tick falls within the run.

Sampled communication is selected by connection metadata, not payload type.
Floating-point, integer and byte samples use the same holding mechanism.
Bytes are copied into owned view/input storage with their declared limits;
no buffer pointer escapes to another participant. The source view's storage is
reused at later instants, and input binding follows the compiled input-writer
index rather than scanning names or all connections per tick.

This first resolver supports zero physical delay with constant holding. A
nonzero sampled delay needs retained signal history and is rejected. Sampled
destinations must have an activation and advertise constant-input support.
An exact event must have a separate event port and an actual `event` callback;
it is consumed at its exact tag even between ticks. There is no implicit
rounding to the next tick or conversion into a sample. Registered exact input
to a sampled port is rejected before execution; a dynamically produced attempt
to overwrite that port is a runtime contract error. An event-to-tick conversion
is not yet implemented.

## Validation and boundaries

Every participant must advertise complete registered work. The policy checks
required adapter periods/phases and time resolution against the configured
activation, rejects duplicate/missing required activations, and checks actual
post-initialization capabilities. A participant with an `advance` operation
requires a hybrid director and is rejected by this discrete profile. The
periodic and conservative-clock services cannot both own one runtime.

No claim of complete composition restoration follows from leaf snapshots:
periodic director state, frozen views and its pending ticks must also be saved
before a future composite can advertise that contract. The current periodic
policy runs irreversibly and allocates no such snapshots. Native public setup and [V2 TOML/Python selection](runtime_configuration.md) are supported; `examples/runtime/periodic.toml` is runnable.

## Run the example and tests

```sh
.venv/bin/meson compile -C build
build/examples/native_periodic
.venv/bin/meson test -C build periodic native_periodic_example --print-errorlogs
```

The example prints `A ticks=8; B ticks=2; B samples=1,5`. A activates at
`0,1,2,3,4,5,6,7 ms`, B at `0,4 ms`, over `[0,8 ms)`. Their initial outputs are
1 and 2. B's first sample sees A's initialization output, and its sample at
4 ms sees A's accepted output from 3 ms rather than the simultaneous A tick.

`tests/test_periodic.c` proves T14, phase/nonzero-start behavior, held-value
provenance, float/integer/byte holding, normalized semantic-order equality under
reversed registration and reset, tracing off/on, immediate exact events between
ticks, same-physical-time sampling despite an earlier event reaction, and
half-open event termination. It also exercises a portless participant, an empty
activation interval, times near infinity, conflicting timing/capability errors,
and checked arithmetic overflow.
