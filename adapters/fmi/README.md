# Native FMI 3 Co-Simulation adapter

`libtempo_fmi` is an optional native adapter using libxml2 and POSIX dynamic
loading. It uses installed Tempo interfaces only. The kernel and policy sources
have no FMI dependencies. Meson enables it when libxml2 is available; force it
with `-Dfmi=enabled` or build core alone with `-Dfmi=disabled`.

The first profile accepts an **absolute extracted FMU directory** with
`modelDescription.xml`, `resources/` and `binaries/x86_64-linux/<modelIdentifier>.so`
(or `aarch64-linux` on that host). Unzip is a setup operation. No Python code runs
in the repeated get/set/step/event/state path. Scalar Float64 continuous inputs
and outputs are mapped by XML names/value references. Parameters retain FMU
defaults. Arrays, clocks, structural parameters, discrete inputs, other port
types, execution-tool dependencies and non-variable communication steps are
rejected. Time units are seconds (an absent independent-variable unit is assumed
to mean seconds); other declared units are rejected. This is not a general FMU
importer or an implementation of every optional FMI feature.

## Use and ownership

Include `tempo/fmi.h`, link `libtempo_fmi` and `libtempo`. Initialize a versioned
`tempo_fmi_config_t`, call `tempo_fmi_open`, add its ports with
`tempo_fmi_add_ports`, and bind `tempo_fmi_adapter(instance)` with that instance.
Successful binding transfers destroy ownership to the runtime. On binding/setup
failure before ownership transfer, call `tempo_fmi_free`. `tempo_fmi_error`
retains adapter detail; runtime errors also identify the failed participant.
The installed CFFI declarations include the optional API/config layout; load the
optional library separately with the same FFI object. The high-level Python/TOML runner supports `type="fmi3"`; see [configuration](../../docs/runtime_configuration.md) and `examples/runtime/fmi.toml`.

Initialization instantiates CS, enters/exits Initialization Mode, and performs
bounded discrete iteration before Step Mode when the FMU declares Event Mode.
No zero-duration DoStep is issued. Candidate outputs are sampled values; this
profile does not automatically turn changed Float64 outputs into exact events.
Explicit sampling/conversion remains a composition decision.

An event-mode FMU also has an unconnected private INT64 input `__fmi_event`.
A discovered internal event stages one occurrence at the next microstep of its
original physical time. The hybrid director establishes the pre-event region
state and authorizes that occurrence; the adapter then enters Event Mode,
applies inputs, iterates discrete states and returns to Step Mode. Known next
event times cap steps. Registration flags and pending mode transitions are part
of its checkpoint. This permits early-boundary restoration/replay without
consuming a mode change twice. No simulator-name test appears in a policy.

`lastSuccessfulTime` is checked on **every** return, including earlyReturn=false.
The nearest integer nanosecond is accepted only within the configured positive
`time_tolerance_ns < 0.5` (examples use 0.001 ns). Out-of-grant values and
unrepresentable/nonfinite times fail. Large absolute times that lose nanosecond
resolution fail rather than drift. The tolerance accounts for floating-point
representation, not model overshoot. Discard/error/fatal statuses fail explicitly;
no output arguments from an unsuccessful DoStep are treated as valid progress.
Terminated instances are not stepped again; the current numerical directors do
not support treating an early model-requested finish as a completed full region.
That remains a reported incompatibility, not successful end-time execution.

## Restoration and capability limits

FMU state support is optional. The adapter advertises complete restoration only
when XML declares `canGetAndSetFMUState`, all three functions resolve, and setup
explicitly supplies `replay_safe=1`. That flag is the model provider's assurance
that FMU state covers relevant behavior, replay is deterministic, and external
irreversible effects are absent. State support alone cannot establish the last
two facts. `checkpoint_budget` reserves an asserted upper bound for the opaque
FMU state and wrapper token; FMI's opaque state API cannot measure its allocation.
Use a verified model bound. The included fixtures have bounded, fixed-size state.

A token owns an FMU state plus adapter time, next-event time, pending transition,
registration and termination state. Runtime slots/queues remain owned by Tempo's
state services. Tokens are released before instance destruction. DoStep always
receives `noSetFMUStatePriorToCurrentPoint=false`: retaining an earlier region
checkpoint must remain legal. State serialization, algebraic reevaluation,
reset, distributed FMI deployment and optimistic FMI execution are not advertised.
A state-less FMU is rejected by the restorable numerical/hybrid profiles before
initialization. A smooth no-input FMU can instead satisfy the conservative leaf
profile. Event-mode inputs require the restorable hybrid profile; no guessed
output bound is advertised.

## Reproduce the tests

```sh
.venv/bin/meson configure build -Dfmi=enabled
.venv/bin/meson test -C build fmi --print-errorlogs
```

The repository-built FMU implements `x'=u+mode`, initially zero, with a mode
change at 0.3 s. It checks FMI call states, positive steps and permission to
restore. The hybrid run reaches 1 s with x=0.7 and exactly one boundary reaction.
Variants test a short return with earlyReturn=false, meaningful overshoot,
missing state capability and unsupported arrays. Its packaging Python runs once
at build time only. The normal test currently packages the x86_64 Linux fixture.

External reference, built without source modifications:

```sh
git clone --depth 1 --branch v0.0.39 https://github.com/modelica/Reference-FMUs.git /tmp/tempo-reference-fmus
cmake -S /tmp/tempo-reference-fmus -B /tmp/tempo-reference-fmus-build \
  -DFMI_VERSION=3 -DMODEL_NAMES=Dahlquist -DWITH_FMUSIM=OFF
cmake --build /tmp/tempo-reference-fmus-build --target Dahlquist -j 2
.venv/bin/meson configure build \
  -Dfmi_reference=/tmp/tempo-reference-fmus-build/temp/Dahlquist
.venv/bin/meson test -C build fmi_reference fmi_reference_conservative fmi_reference_replay --print-errorlogs
# Or directly:
build/examples/native_fmi /tmp/tempo-reference-fmus-build/temp/Dahlquist
build/examples/native_fmi /tmp/tempo-reference-fmus-build/temp/Dahlquist conservative
build/examples/native_fmi /tmp/tempo-reference-fmus-build/temp/Dahlquist replay
```

The conservative run uses the same adapter unchanged. The replay probe uses
public trial operations to save, step, restore and repeat each of ten intervals;
both the actual reached tag and output must agree on replay.

The produced archive is `/tmp/tempo-reference-fmus-build/fmus/Dahlquist.fmu`.
The test uses the build's extracted tree. Reference commit:
`c8d4e6d90fa14be49d7622badf30e38eebea5e0a` (v0.0.39). Observed Linux x86_64/GCC
9.5.0: reached_ns=1000000000, x=0.34867844009999999, capabilities=0x86bc.
This is `0.9^10`, the reference FMU's Euler method at 0.1 s, not the exact
continuous solution `exp(-1)`. The measured archive SHA256 was
`2190055a6e0093a0c2a50a0ec4ba330d2f09093aa39375f7ffe3c724776110c8`;
archive timestamps can change its hash on rebuild.

## Upstream sources

Headers are unmodified official FMI v3.0.2 files from
<https://github.com/modelica/fmi-standard/tree/v3.0.2/headers>, under the included
BSD-2-Clause license (`vendor/LICENSE.txt`). SHA256:

- fmi3FunctionTypes.h: d247d1c5fbf58e32379f1d38e7f73990709e0501fc4a9b3901ce3f9638503a0f
- fmi3Functions.h: 038358fb0209c3547fe8c6f03b80582960c93ce0a7d342b0d9348c8ce6137784
- fmi3PlatformTypes.h: 1aa81efddeb84b0d9425f9226969525bd034cb63848c086b6696655179500616

State/step transitions follow the [FMI 3.0.2 specification](https://fmi-standard.org/docs/3.0.2/).
The [Reference-FMUs project](https://github.com/modelica/Reference-FMUs/tree/v0.0.39)
provides the independent model. This evidence completes a narrow native FMI
profile, not the FastDyn portion of M7 or the assignment-wide M8 delivery.
