# Examples

Run these from the repository root, with the library built
(`meson setup build && ninja -C build`) and the package installed
(`pip install -e .`).

| Example | What it shows |
| --- | --- |
| [`motor_and_sensor.py`](motor_and_sensor.py) | The motivating configuration: firmware → world → firmware, and the causal chain recovered from the trace afterwards. |
| [`same_time_chain.py`](same_time_chain.py) | Zero-delay connections, and why `(time, microstep)` is the scheduler's clock rather than time alone. |
| [`two_firmware.toml`](two_firmware.toml) | The same federation as a TOML experiment file, for `tempo-run`. |
| [`fastdyn/`](fastdyn/) | A **real simulator**: tempo drives a FastDyn/QEMU guest as a co-simulation slave over its QMP virtual-time budget. Runs against a fake budget server if FastDyn is not present. |
| [`fastdyn/rlc_demo.py`](fastdyn/rlc_demo.py) | **Real firmware, real physics.** The guest drives an RLC circuit through a GPIO pin and reads the capacitor back, with tempo owning the clock for both. Add `--plot` for a figure. |
| [`fastdyn/rlc_pair_demo.py`](fastdyn/rlc_pair_demo.py) | **Two guests on one clock.** Do two independently emulated firmwares land on the same time axis? Measured answer, with a plot. |
| [`fastdyn/rlc_tempo_demo.py`](fastdyn/rlc_tempo_demo.py) | **tempo owns the physics.** No FastDyn world plugin: the circuit is a tempo participant, and the firmware reaches it through a shared-memory mailbox. |
| [`fastdyn/rlc_shared_demo.py`](fastdyn/rlc_shared_demo.py) | **Two firmwares, one circuit.** A actuates, B observes, B cannot touch the circuit. The design document's motivating configuration. |

```console
$ python examples/motor_and_sensor.py
$ python examples/same_time_chain.py
$ tempo-run examples/two_firmware.toml --stats --dump-trace 20
$ tempo-run examples/two_firmware.toml --explain
```

The first three use `Mock` participants. That is deliberate: the scheduler's
semantics are pinned down against synthetic participants before any real
simulator is attached, so that when FMI and FastDyn arrive there is something
trustworthy to attach them to.

[`fastdyn/`](fastdyn/) is the other half of that bargain — a real QEMU guest
under tempo's clock, and then a real firmware driving a real physical model.
Attaching it found three bugs in tempo and one in the adapter that no amount
of mock testing had; its README lists them.

## Native V2 exact events

```
.venv/bin/meson compile -C build
./build/examples/native_events
```

Expected: `sink count=2, last tag=3:1, committed events=3`.
A source timer at 3 ns emits two identical integer occurrences. Both reach the
sink at microstep 1 without changing physical time. This uses the new public
adapter/runtime/policy interfaces; no Python callbacks execute the run.
See [runtime_api.md](../docs/runtime_api.md) for the implemented profile and
remaining runtime assignment work.

The same native event adapters also run under the conservative policy:

```
./build/examples/native_events --conservative
```

It produces the same count, logical tag and accepted event count. Conservative
advancement of native source/integrator fixtures is exercised by
`meson test -C build coordination`; the bound/grant contract is documented in
[coordination.md](../docs/coordination.md).

## Native sampled numerical coupling

`native_numerical.c` runs two restorable integrators through the public numerical
director. `build/examples/native_numerical` uses Jacobi; add `--gauss-seidel`,
`--reverse`, and/or `--iterate` to change only policy configuration, not adapters.
The default one-step result is `A=2 B=2.5 reached=500000000 ns`; iteration
converges to `A=2.66666666667 B=3.33333333333`. See
[the numerical profile](../docs/numerical.md) for the exact conventions.

Add `--adaptive` to `native_numerical` to compute one coarse step and two private
half-steps. The default refined result is `A=2.0625 B=2.625`; `--iterate` and
`--gauss-seidel` also work with this step controller. Both examples are registered
with Meson. The adapter code remains unchanged.

## Native multiple rates

`build/examples/native_periodic` runs A every 1 ms and B every 4 ms over
`[0,8 ms)`. It prints `A ticks=8; B ticks=2; B samples=1,5`. Both use the same
native adapter with different period configuration. Sampled connections freeze
before each physical instant's reactions and hold between destination ticks.
See [periodic execution](../docs/periodic.md) for phase and exact-event behavior.

## Native hybrid execution

```sh
build/examples/native_hybrid
build/examples/native_hybrid --adaptive
```

Both run a restorable integrator with an exact input at `0.3 s` and assert
`x(1 s)=0.7`, one event reaction and the actual reached time. See
[the hybrid contract](../docs/hybrid.md) for hidden-boundary recovery tests.

## Native numerical hierarchy

```sh
build/examples/native_composition
build/examples/native_composition --gauss-seidel
```

The same two child integrators execute under a local Jacobi or Gauss–Seidel
director inside one parent participant, producing `(2,2.5)` or `(2,3)` at
`0.5 s`. See [composite ownership and boundaries](../docs/composition.md).
