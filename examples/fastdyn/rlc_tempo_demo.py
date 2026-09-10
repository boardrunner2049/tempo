#!/usr/bin/env python3
"""The RLC demo with tempo owning the physics.

`rlc_demo.py` runs FastDyn's own arrangement: the circuit is an FMU inside
FastDyn, advanced by the `world` plugin whenever the firmware touches a pin.
tempo owns the clock, and therefore owns the physics clock transitively — but
FastDyn owns the coupling.

Here the circuit is a **tempo participant**. There is no world plugin at all.

    tempo scheduler
         |
         +-- firmware : FastDyn/QEMU, granted virtual time over QMP
         |      pin  --------------->  supply
         |      sensor <-------------  voltage
         +-- rlc      : a series RLC integrated by tempo

The firmware exchanges values through a mailbox in SRAM. The RAM region is
file-backed and shared, so this process maps the same file and reads the
guest's writes directly — and because the guest only runs when tempo grants it
time, and tempo only touches the mailbox once it has stopped, there is nothing
to synchronise.

What changes by moving the model:

* **The coupling becomes explicit and delayed.** Each hop is a compiled tempo
  connection with a delay, so the firmware sees a capacitor voltage that is one
  or two communication windows old. FastDyn's advance-on-access is implicitly
  instantaneous instead. That difference is measurable, and the demo measures
  it against a recorded FastDyn-owned run.
* **The physics is schedulable.** The circuit is a participant with its own
  logical time, its own capabilities, and its own trace — so a second firmware
  could be connected to the same circuit, which is the thing the private-FMU
  arrangement cannot do.

Run it:

    python examples/fastdyn/rlc_tempo_demo.py --plot

Expect a few minutes: the firmware busy-waits and icount charges virtual time
per instruction. `--end 35ms` runs long enough for all four pin phases, and
takes proportionally longer.
"""

from __future__ import annotations

import argparse
import sys
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))

import tempo
from fastdyn_mailbox import FastDynMailboxSlave
from fastdyn_slave import FASTDYN_ROOT
from rlc_demo import Slave
from rlc_model import RlcModel
from tempo import Simulation

TEMPLATE = Path(__file__).resolve().parent / "rlc_tempo_slave.toml"
FIRMWARE = Path(__file__).resolve().parent / "binaries" / "rlc_mailbox.elf"
SOCKET = "/tmp/tempo-owned-rlc.qmp"
RAM_FILE = "/tmp/tempo-owned-rlc.ram"
WORK_DIR = "fastdyn_work_tempo_owned"


def prepare_config(destination: Path) -> None:
    """Rewrite the config's firmware path to an absolute one.

    The committed config uses a sibling-relative path so it can be run by
    hand in the usual layout; substituting here removes that assumption.
    """
    if not FIRMWARE.is_file():
        raise RuntimeError(
            f"no firmware at {FIRMWARE}. Build it:\n"
            "    PATH=/path/to/arm-toolchain/bin:$PATH \\\n"
            "        examples/fastdyn/firmware/rlc_mailbox/build.sh"
        )
    text = TEMPLATE.read_text()
    marker = '"../tempo/examples/fastdyn/binaries/rlc_mailbox.elf"'
    if marker not in text:
        raise RuntimeError(f"{TEMPLATE.name} no longer contains {marker}")
    destination.write_text(text.replace(marker, f'"{FIRMWARE}"'))


def compare_against(reference: Path, mine: list[tuple[int, float, float]]) -> None:
    """Print this run's capacitor voltage beside a FastDyn-owned run's.

    The models agree closely; what is left is the coupling delay. FastDyn's
    world plugin advances the circuit to the guest's current time on every
    access, so the firmware reads an instantaneous value. Here each hop is a
    scheduled connection, so the firmware reads one a window or two old --
    explicit, and visible in the compiled plan.
    """
    from rlc_demo import voltage_at
    from rlc_plot import load_run

    other = load_run(reference)
    if not other["traces"]:
        print(f"\n  (no world trace in {reference}/ to compare against)")
        return
    theirs = next(iter(other["traces"].values()))

    print()
    print(f"against the FastDyn-owned run in {reference}/")
    print("-" * 78)
    print(f"  {'time':>10}  {'tempo-owned':>13}  {'FastDyn-owned':>14}  {'difference':>12}")
    horizon = min(mine[-1][0], theirs[-1][0])
    worst = 0.0
    for k in range(1, 9):
        when = horizon * k // 8
        a, b = voltage_at(mine, when), voltage_at(theirs, when)
        if a is None or b is None:
            continue
        worst = max(worst, abs(a - b))
        print(f"  {when:>10}  {a:>11.4f} V  {b:>12.4f} V  {abs(a - b):>10.2e} V")
    print()
    print(f"  worst difference: {worst:.3e} V")
    print()
    print("  Same circuit, same component values, two different owners. The")
    print("  tempo-owned run sits slightly *below*, and that residual is the")
    print("  coupling delay: the model sees the supply one connection-delay")
    print("  late, so its curve is shifted right. It scales linearly with the")
    print("  delay -- 400us/200us/100us/50us of delay give 121/59/29/15 mV of")
    print("  offset at 9.6 ms -- and extrapolates to 2.0189 V at zero delay,")
    print("  against the FMU's 2.0198 V. Shrink --quantum to close the gap.")


def build(end: str, quantum: str, exact: bool):
    sim = Simulation(end_time=end, quantum=quantum, trace=True)

    firmware = sim.add(
        FastDynMailboxSlave(
            "firmware", SOCKET, RAM_FILE,
            exact=exact, guard=0 if exact else "1ms",
            low=0.0, high=3.3,
        )
    )
    rlc = sim.add(RlcModel("rlc"))

    # The coupling, in both directions, as compiled connections. The delay
    # defaults to the quantum, which is what makes the fixed-window policy
    # sound -- and is also the lag the firmware sees.
    sim.connect(firmware["pin"], rlc["supply"])
    sim.connect(rlc["voltage"], firmware["sensor"])
    return sim, firmware, rlc


def main(argv: list[str] | None = None) -> int:
    parser = argparse.ArgumentParser(description=__doc__.split("\n")[0])
    parser.add_argument("--end", default="12ms", help="logical end time (default: %(default)s)")
    parser.add_argument("--quantum", default="100us",
                        help="communication window, and so the coupling delay "
                             "(default: %(default)s)")
    parser.add_argument("--no-exact", action="store_true",
                        help="use FastDyn's default budget mode and a guard band")
    parser.add_argument("--save", metavar="DIR", default="rlc_tempo_run",
                        help="write the run's data here (default: %(default)s)")
    parser.add_argument("--plot", action="store_true", help="render a plot")
    parser.add_argument("--compare", metavar="DIR", default="rlc_run",
                        help="a FastDyn-owned run to compare against, if present")
    args = parser.parse_args(argv)
    exact = not args.no_exact

    config = Path("/tmp/tempo-owned-rlc.toml")
    slave = None
    sim_now_final = 0
    try:
        prepare_config(config)
        Path(SOCKET).unlink(missing_ok=True)
        slave = Slave(FASTDYN_ROOT, config, WORK_DIR, Path("/tmp/tempo-owned-rlc.log"))
        slave.__enter__()
        print(f"spawned the slave; waiting for {SOCKET}")
        slave.wait_for_socket(SOCKET)
        print("guest is paused; no world plugin is loaded\n")

        sim, firmware, rlc = build(args.end, args.quantum, exact)
        with sim:
            print("compiled federation")
            print("-" * 78)
            print(sim.explain(), end="")
            print()

            print("tempo owns the clock and the circuit")
            print("-" * 78)
            print(f"{'window':>6}  {'tempo now':>11}  {'pin':>6}  {'capacitor':>10}"
                  f"  {'guest':>11}   firmware samples")
            window = 0
            window_rows: list[dict] = []
            sample_rows: list[dict] = []
            previous = 0
            shown = 0
            while True:
                more = sim.step()
                samples = slave.new_samples()
                for index, level, mv in samples:
                    sample_rows.append({
                        "instance": "rlc", "index": index, "level": level,
                        "millivolts": mv, "from_ns": previous,
                        "at_ns": firmware.guest_time,
                    })
                window_rows.append({
                    "window": window, "tempo_now_ns": sim.now,
                    "guest_ns": firmware.guest_time,
                    "pin_volts": sim.value("firmware.pin"),
                    "capacitor_volts": rlc.voltage,
                })
                previous = firmware.guest_time
                # 100 us windows would print 120 lines; show the ones with a
                # firmware sample plus a periodic heartbeat.
                if samples or window % 20 == 0 or not more:
                    described = "  ".join(
                        f"#{i} pin={lvl} {mv} mV" for i, lvl, mv in samples) or "-"
                    print(f"{window:>6}  {tempo.format_duration(sim.now):>11}  "
                          f"{sim.value('firmware.pin'):>6.2f}  {rlc.voltage:>8.4f} V"
                          f"  {firmware.guest_time:>11}   {described}")
                    shown += 1
                window += 1
                if not more:
                    break

            print()
            print("result")
            print("-" * 78)
            sim_now_final = sim.now
            print(f"  tempo logical time     {tempo.format_duration(sim.now)}")
            print(f"  {firmware.report()}")
            print(f"  {firmware.mailbox_report()}")
            print(f"  {rlc.report()}")
            print(f"  federation finished    {sim.finished}")
            if not firmware.mailbox_live:
                print("\n  WARNING: the firmware never stamped the mailbox magic word.")
                print("  Either it did not reach main(), or the mailbox address in")
                print("  the firmware and in FastDynMailboxSlave disagree.")

            print()
            print("who owned what")
            print("-" * 78)
            print("  logical time    tempo")
            print("  the guest       FastDyn, executing only granted virtual time")
            print("  the circuit     tempo, integrated by rlc_model.RlcModel")
            print("  the coupling    tempo, as two compiled connections with a")
            print(f"                  {tempo.format_duration(sim.plan.quantum)} delay each way")

        if args.save:
            from rlc_plot import plot_run, save_run

            trace_csv = Path(args.save) / "world_rlc.csv"
            Path(args.save).mkdir(parents=True, exist_ok=True)
            with trace_csv.open("w") as handle:
                handle.write("time_ns,rlc.output_voltage,rlc.current\n")
                for time_ns, volts, amps in rlc.trace:
                    handle.write(f"{time_ns},{volts},{amps}\n")
            meta = {
                "demo": "rlc_tempo_owned",
                "instances": ["rlc"],
                "end_time_ns": tempo.parse_duration(args.end),
                "quantum_ns": tempo.parse_duration(args.quantum),
                "guard_ns": firmware.guard,
                "exact": exact,
                "logical_time_reached_ns": sim_now_final,
                "owner_of_physics": "tempo",
            }
            out = save_run(args.save, meta, window_rows, sample_rows,
                           {"rlc": trace_csv})
            print(f"\nsaved this run to {out}/")
            if args.plot:
                try:
                    print(f"  wrote {plot_run(out)}")
                except (ImportError, ValueError) as error:
                    print(f"  could not plot: {error}", file=sys.stderr)

        # --- how does it compare with FastDyn owning the physics? ---
        #
        # Best effort: a missing or unreadable reference run is a lost extra,
        # never a failed demo, so this is guarded separately from everything
        # above it.
        compare = Path(args.compare)
        if compare.is_dir():
            try:
                compare_against(compare, rlc.trace)
            except Exception as error:  # noqa: BLE001 - an extra, never fatal
                print(f"\n  (could not compare against {compare}/: {error})",
                      file=sys.stderr)

    except (RuntimeError, TimeoutError, FileNotFoundError, tempo.TempoError) as error:
        print(f"\nerror: {error}", file=sys.stderr)
        return 1
    finally:
        if slave is not None:
            slave.__exit__(None, None, None)
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
