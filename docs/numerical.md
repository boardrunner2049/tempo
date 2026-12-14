# Native numerical regions

The `numerical` policy executes a single region covering the compiled plan.
It uses only installed public headers and the public shared-library services
in `tempo/numerical.h`. The same adapter runs with Jacobi, Gauss–Seidel,
iterative Jacobi and iterative Gauss–Seidel. This initial profile supports
zero-delay floating sampled connections with constant interval inputs. Exact
boundaries require the forthcoming hybrid director; delayed samples require a
signal-history resolver. Neither is silently approximated by this profile.

Select `tempo_numerical_policy()` with a versioned
`tempo_numerical_config_t`. Gauss–Seidel requires an explicit permutation of
participant IDs. Jacobi optionally accepts such a permutation for host order;
its inputs remain frozen regardless of that order. The configuration and
order are copied. `step` is an integer nanosecond interval, capped at the run
end; it is never a connection delay. The initial interval profile requires
variable stepping, pre-event stopping, constant input support, staged effects
and complete restoration from every participant. It deliberately rejects even
noniterative regions without complete restoration until their noninterruptible
contract can be validated. The TOML/Python high-level configuration front end
has not yet been connected to this director; CFFI exposes the native API.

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
Reset and destruction release active trials. A reset invalidates trial tokens
even if a subsequent adapter reset fails; a policy can consult
`tempo_runtime_trial` during cleanup. Trials currently cannot nest or accept
substeps provisionally under another trial; that service is needed for the
step-doubling controller and nested regions.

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
residual and is not a performance benchmark. The complete M3 milestone also
requires adaptive, periodic and hybrid evidence; those are not claimed here.
