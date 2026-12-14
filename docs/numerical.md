# Native numerical regions

The `numerical` policy executes a single region covering the compiled plan.
It uses only installed public headers and the public shared-library services
in `tempo/numerical.h`. The same adapter runs with Jacobi, Gauss–Seidel,
iterative Jacobi and iterative Gauss–Seidel, with fixed or adaptive steps. This initial profile supports
zero-delay floating sampled connections with constant interval inputs. Exact
boundaries use the separate [hybrid director](hybrid.md); delayed samples require
a signal-history resolver and remain rejected. Neither is silently approximated.

Select `tempo_numerical_policy()` with a versioned
`tempo_numerical_config_t`. Gauss–Seidel requires an explicit permutation of
participant IDs. Jacobi optionally accepts such a permutation for host order;
its inputs remain frozen regardless of that order. The configuration and
order are copied. `step` is an integer nanosecond interval, capped at the run
end; it is never a connection delay. The initial interval profile requires
variable stepping, pre-event stopping, constant input support, staged effects
and complete restoration from every participant. It deliberately rejects even
noniterative regions without complete restoration until their noninterruptible
contract can be validated. The [V2 TOML/Python configuration](runtime_configuration.md) selects this director with separate coupling, iteration and step-control fields.

## Input views and publication

`tempo_sample_view_capture` owns a copy of every output, including byte storage,
its original sample tag and generation. It survives model restoration.
`tempo_sample_view_bind` resolves compiled sampled connections into one
participant's inputs and records the intended `[start,end]` interval alongside
the source sample tag. No exact event is converted into a sampled value.
Views borrow the runtime/plan, must be freed by their owner, and must not
outlive the runtime. Refresh replaces only one producer's entries.

Jacobi uses one captured input generation for the whole sweep. Gauss–Seidel
refreshes its working view after each producer, so a later participant can use
an endpoint sample as a constant estimate over the same interval. That sample
retains its endpoint timestamp; its use as an estimate does not retimestamp an
event. In the two-integrator example, reversing Jacobi order changes nothing,
whereas reversing Gauss–Seidel order intentionally changes the method.

Output slots remain adapter candidate storage. Public inspection can see
provisional candidates and must consult the separate committed clock. They
are not automatically routed to another participant or an external sink.
Only the selected view supplies a numerical consumer's inputs.

## Trial ownership and recovery

`tempo_trial_begin` saves every participant's complete model token, clocks,
input/output slots, input provenance and logical emission counter using the
state service. It verifies a common idle boundary and rejects pending exact
boundaries that need hybrid handling. The trial holds all newly emitted effects
in private storage. Dispatch, injection and conservative coordination cannot
mutate the queue during a trial; the existing queue therefore remains intact
rather than being copied into a rollback snapshot. Transmission-instance
allocation, receipt knowledge and diagnostics are never restored.

Each provisional advance has a distinct recorded request, grant and actual
result. The service checks result identity, phase, time range, resolution,
stop reason and finite outputs. A participant may execute once per sweep.
An early result is preserved; this first director restores the trial and
reports that hybrid recovery is required rather than accepting an overrun.
The separate `tempo_trial_evaluate` operation invokes the adapter's algebraic
callback at unchanged physical time. Emission and timer registration during
that operation are contract errors.

For iteration, the policy retains its guess and working/candidate copies
outside restored state. Every retry restores the interval's original state,
clears private effects and rebinds the new estimates. It computes the maximum
normalized difference over the connected floating output variables, using
`atol + rtol * max(abs(candidate), abs(guess))`. Nonfinite residuals or exhaustion
of `max_iterations` restore the baseline and report the worst output and
residual; they do not accept the final attempt.

Acceptance validates a completed sweep and reserves the entire effect batch
before publishing it. It advances the committed clocks once and releases all
checkpoints. Discard restores and releases, including after a callback failure.
Reset and destruction release the complete active trial stack. A reset invalidates trial tokens
even if a subsequent adapter reset fails; a policy can consult
`tempo_runtime_trial` during cleanup. Trials can nest to a bounded depth of 64. A child owns its starting model
snapshots and the suffix of private effects it created. Child rejection removes
only that suffix. Child acceptance preserves state/effects provisionally in the
parent and does not move committed clocks. Only the top trial can execute,
rewind, accept or discard. Outer acceptance commits the complete accepted
interval once. Trial IDs remain distinct across nested levels and retries;
they are not model state. The depth limit has a cleanup regression test.

Each progress call executes at most its budget of adapter calls. Numerical
iterations, rejected sweeps, accepted steps, advances, grants and checkpoint
memory are counted. Diagnostic trial records include residual and iteration;
tracing does not control acceptance. In this first counter profile `retries`
counts baseline restoration, including final rejected-trial cleanup.

## Executable evidence

Build and run:

```sh
.venv/bin/meson compile -C build
.venv/bin/meson test -C build numerical --print-errorlogs
build/examples/native_numerical
build/examples/native_numerical --gauss-seidel
build/examples/native_numerical --gauss-seidel --reverse
build/examples/native_numerical --iterate
build/examples/native_numerical --gauss-seidel --iterate
```

For a single `0.5 s` step from `(1,2)`, these print `(2,2.5)`, `(2,3)`,
`(2.25,2.5)`, and approximately `(8/3,10/3)` for both iterative methods.
`--reverse` also works with Jacobi and leaves its answer unchanged.

`tests/test_numerical.c` exercises T07–T11, trial-effect isolation relevant to
T12, failed callback restoration, partial-trial reset/destruction, failed-reset
cleanup, delayed-signal rejection, and provenance. The algebraic loop converges
to `(8/7,2/7)` without advancing clocks or integrating state. A divergent loop
fails with no accepted output. A repeated candidate timer is invisible during
retries and appears once after acceptance, with its logical emission restored
and its transmission identity never reused.

The same test prints endpoint errors for all four methods at 4, 8 and 16 steps
over one second against the analytic hyperbolic-function solution. Errors must
decrease under refinement. This accuracy check is distinct from the coupling
residual and is not a performance benchmark. Separate [periodic](periodic.md) and [hybrid](hybrid.md) profiles provide
the multirate and exact-boundary evidence.


## Step doubling

Set `step_control=TEMPO_STEP_DOUBLING` in the numerical configuration. Supply
`min_step`, `max_step`, `max_retries`, `error_absolute_tolerance` and
`error_relative_tolerance`. These error-estimator tolerances are separate from
the tolerances of an iterative coupling solve. All floating output variables
are selected for error estimation, including unconnected floating outputs;
nonfloating outputs are not numerical error indicators.

An outer trial saves the region at the beginning of an attempted interval.
A child computes one complete coarse step. The policy saves its output view
outside model restoration, then rewinds the outer trial. Two further children
compute the half-steps, each using the selected Jacobi/Gauss–Seidel exchange
and, if selected, fixed-point iteration. The second half-step reconstructs its
input estimates from the midpoint. Accepting either child remains provisional.
The estimator compares the coarse and refined endpoints with the configured
normalized scales. If it is at most one, the outer trial accepts the refined
state once. Otherwise the entire attempt is restored before reducing the step.

The next rejected-attempt size is half the old size, rounded down to the grid
that admits two equal, positive, resolution-aligned halves. This grid is twice
the checked least common multiple of the participant resolutions. Step settings
and the overall run interval must lie on it. If reduction would fall below
`min_step`, or the retry limit is exhausted, the run fails explicitly after
restoring the attempt. A step with error at most `0.25` proposes twice its size,
capped at `max_step`; other accepted steps retain their size. Every proposal
is capped at the end boundary. A final boundary-clipped interval may be shorter
than `min_step`, but it cannot be reduced below that minimum after rejection.
No zero-duration step or floating-point accumulated clock is used.

This controller is an error indicator, not a proof of accuracy. Its initial
smooth-interval profile rejects generated exact effects and early event
boundaries after restoring the attempt. The separate hybrid profile supports
restoration/localization and compares owned semantic effect histories before
accepting adaptive or iterative trials. It never treats matching
numeric endpoints as proof that different discrete-event histories agree.

The runtime reports `error_estimates`, `error_rejections`, and
`provisional_accepts` separately from coupling iterations and committed
`accepted_steps`. Diagnostic records distinguish provisional child acceptance
from outer acceptance. Repeated progress calls obey the same work budget during
coarse, refined and rejected attempts; tests use a budget of one adapter advance.

```sh
build/examples/native_numerical --adaptive
build/examples/native_numerical --adaptive --gauss-seidel --iterate
```

The default adaptive example accepts `(2.0625,2.625)` at `0.5 s`, using absolute
tolerance `0.13`. With tolerance `0.1`, the acceptance test verifies rejection
and then `(1.515625,2.28125)` at `0.25 s`, not at the original deadline. Tests
also verify all four coupling variants in both orders against two fixed
half-steps; midpoint state with unchanged committed clocks; endpoint clipping;
bounded growth; minimum, representability and retry failures; and nested
cleanup after save, advance or reset failures. Numerical and runtime-statistic
CFFI layouts were extended with the native headers; the descriptor size check
rejects older development numerical-config layouts rather than reinterpreting
them. These V2 development interfaces are not yet a stable released ABI.

Both fixed and adaptive numerical runs honor the half-open event convention:
continuous state can reach the configured end boundary while a queued exact
event at `(end,0)` remains unexecuted. An earlier exact event still requires
the hybrid director. This distinction has a native regression test.
