# Installed-interface policy

`policy.c` is a separately compiled physical-time-slice event director. Each
progress call dispatches at most the fairness budget and yields when the next
physical time changes. Runtime services retain event identity, ordering,
microsteps, publication and end-boundary validation. Its requirements accept
only registered exact-event work; numerical, opaque and speculative execution
are not silently substituted. Configuration is empty; the state owns one small
allocation and borrows the runtime through destruction. No rollback capability
is advertised.

The existing `native_events.c` participants are reused unchanged, with only the
policy selection compiled for this example. Their two equal emissions must both
reach the sink at `(3,1)`. The installed test also runs the policy inside nested
composites and beneath a conservative parent.

From a fully built checkout:

```sh
meson test -C build external_policy_installed --print-errorlogs
```

The test installs to a temporary staging directory, copies the two application
sources outside the checkout, and invokes the compiler using only pkg-config's
installed headers and shared library. No private include path or internal test
library is used. All temporary artifacts are removed on success or failure.
For an already installed SDK, compile directly:

```sh
cc -std=c11 -DTEMPO_EXAMPLE_POLICY examples/native_events.c \
  examples/external_policy/policy.c $(pkg-config --cflags --libs tempo) -o policy-example
./policy-example
```

Set the platform's shared-library search path to the SDK libdir if it was
installed outside the system loader paths.
