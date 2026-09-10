#!/usr/bin/env python3
"""Two firmwares interacting through one circuit that tempo owns.

This is the configuration the design document opens with:

    Firmware A writes an actuator command
            |
            v
    the physical model changes
            |
            v
    the sensor value changes
            |
            v
    Firmware B observes the new sensor value

Two independent FastDyn guests, one RLC circuit, and tempo owning the clock,
the model and the coupling:

    tempo scheduler
         |
         +-- firmware_a : drives the pin  ------>  rlc.supply
         +-- rlc        : one series RLC, integrated by tempo
         +-- firmware_b : reads the capacitor <--  rlc.voltage

What makes this *interaction* rather than mere synchronization is that
`firmware_b`'s own pin is left **unconnected**. B cannot touch the circuit. So
every change B reads was caused by A, through the physics, and the trace can
be made to show that chain.

`rlc_pair_demo.py` could not do this: there each FastDyn owns a private FMU, so
there is no shared state for two guests to meet in.

Run it:

    python examples/fastdyn/rlc_shared_demo.py --plot

Expect several minutes. tempo advances participants one after another, so two
guests cost roughly twice the wall time of one, and the firmware busy-waits
under icount. `--end 18ms` runs long enough for A's pin to go low and for B to
watch the capacitor discharge, at proportionally longer.
"""

from __future__ import annotations

import argparse
import struct
import sys
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))

import tempo
from fastdyn_mailbox import FastDynMailboxSlave
from fastdyn_slave import FASTDYN_ROOT
from rlc_demo import Slave
from rlc_model import RlcModel
from tempo import EventType, Simulation

TEMPLATE = Path(__file__).resolve().parent / "rlc_tempo_slave.toml"
FIRMWARE = Path(__file__).resolve().parent / "binaries" / "rlc_mailbox.elf"

#: Literals in rlc_tempo_slave.toml that must differ per guest.
PER_INSTANCE = {
    "/tmp/tempo-owned-rlc.qmp": "/tmp/tempo-shared-{name}.qmp",
    "/tmp/tempo-owned-rlc.ram": "/tmp/tempo-shared-{name}.ram",
}


def instance_config(name: str, out_dir: Path) -> tuple[Path, str, str]:
    """Write a per-guest config. Returns (config, socket, ram file)."""
    if not FIRMWARE.is_file():
        raise RuntimeError(
            f"no firmware at {FIRMWARE}. Build it:\n"
            "    PATH=/path/to/arm-toolchain/bin:$PATH \\\n"
            "        examples/fastdyn/firmware/rlc_mailbox/build.sh"
        )
    text = TEMPLATE.read_text()
    for literal, pattern in PER_INSTANCE.items():
        if literal not in text:
            raise RuntimeError(
                f"{TEMPLATE.name} no longer contains {literal!r}; this demo "
                "rewrites that field per guest and cannot proceed blindly"
            )
        text = text.replace(literal, pattern.format(name=name))
    marker = '"../tempo/examples/fastdyn/binaries/rlc_mailbox.elf"'
    if marker not in text:
        raise RuntimeError(f"{TEMPLATE.name} no longer contains {marker}")
    text = text.replace(marker, f'"{FIRMWARE}"')

    path = out_dir / f"rlc_shared_{name}.toml"
    path.write_text(text)
    return (path, f"/tmp/tempo-shared-{name}.qmp", f"/tmp/tempo-shared-{name}.ram")


def causal_chain(sim) -> list[str]:
    """Recover one complete A -> circuit -> B chain from the trace.

    Every record carries a logical time, a stable participant id and a global
    sequence number, which is what makes the chain reconstructable after the
    fact rather than something that has to be printed as it happens. This is
    the shape the design document asks for in its dynamic-analysis section.

    Connection ids are resolved from the compiled plan by port path rather
    than assumed from the order they were added, so rewiring the federation
    cannot silently produce a wrong chain.
    """
    plan = sim.plan
    names = [p.name for p in plan.participants]
    slot_path = {port.global_index: port.path for port in plan.outputs}
    ids = {name: index for index, name in enumerate(names)}

    routes = {(route.source, route.dest): route.connection_id
              for route in plan.routes}
    actuate = routes.get(("firmware_a.pin", "rlc.supply"))
    observe = routes.get(("rlc.voltage", "firmware_b.sensor"))
    if actuate is None or observe is None:
        return []
    labels = {
        actuate: "firmware_a.pin -> rlc.supply",
        observe: "rlc.voltage -> firmware_b.sensor",
    }

    def value_of(event) -> str:
        # PORT_WRITE carries the value's bits in arg1; every port here is
        # float64.
        try:
            return f"{struct.unpack('<d', struct.pack('<Q', event.arg1))[0]:.4f} V"
        except (struct.error, OverflowError):
            return f"0x{event.arg1:x}"

    # 0: A writes its pin. 1: that value reaches the circuit. 2: the circuit
    # writes a voltage. 3: that reaches B.
    want = 0
    lines: list[str] = []
    for event in sim.trace:
        stamp = f"  {tempo.format_duration(event.time):>10}"
        if want == 0 and event.type == EventType.PORT_WRITE \
                and event.participant == ids.get("firmware_a") \
                and slot_path.get(event.arg0, "").endswith(".pin"):
            lines.append(f"{stamp}  firmware_a   wrote     pin = {value_of(event)}")
            want = 1
        elif want == 1 and event.type == EventType.ROUTE_DELIVER \
                and event.arg0 == actuate:
            lines.append(f"{stamp}  rlc          received  {labels[actuate]}")
            want = 2
        elif want == 2 and event.type == EventType.PORT_WRITE \
                and event.participant == ids.get("rlc") \
                and slot_path.get(event.arg0, "").endswith(".voltage"):
            lines.append(f"{stamp}  rlc          wrote     voltage = {value_of(event)}")
            want = 3
        elif want == 3 and event.type == EventType.ROUTE_DELIVER \
                and event.arg0 == observe:
            lines.append(f"{stamp}  firmware_b   received  {labels[observe]}")
            break
    return lines


def main(argv: list[str] | None = None) -> int:
    parser = argparse.ArgumentParser(description=__doc__.split("\n")[0])
    parser.add_argument("--end", default="12ms", help="logical end time (default: %(default)s)")
    parser.add_argument("--quantum", default="200us",
                        help="communication window, and the coupling delay "
                             "(default: %(default)s)")
    parser.add_argument("--no-exact", action="store_true",
                        help="use FastDyn's default budget mode and a guard band")
    parser.add_argument("--save", metavar="DIR", default="rlc_shared_run",
                        help="write the run's data here (default: %(default)s)")
    parser.add_argument("--plot", action="store_true", help="render a plot")
    args = parser.parse_args(argv)
    exact = not args.no_exact

    scratch = Path("/tmp")
    slaves: list[Slave] = []
    guests: dict[str, tuple[str, str]] = {}
    try:
        # --- two guests, same firmware, separate everything else ---
        for name in ("a", "b"):
            config, socket_path, ram_file = instance_config(name, scratch)
            guests[name] = (socket_path, ram_file)
            slave = Slave(FASTDYN_ROOT, config, f"fastdyn_work_shared_{name}",
                          scratch / f"tempo-shared-{name}.log")
            slave.__enter__()
            slaves.append(slave)
            print(f"spawned guest {name!r}; waiting for {socket_path}")
        for (name, (socket_path, _ram)), slave in zip(guests.items(), slaves):
            slave.wait_for_socket(socket_path)
        print("both guests are paused; neither has a world plugin\n")

        sim = Simulation(end_time=args.end, quantum=args.quantum, trace=True)
        firmware_a = sim.add(FastDynMailboxSlave(
            "firmware_a", guests["a"][0], guests["a"][1],
            exact=exact, guard=0 if exact else "1ms", low=0.0, high=3.3,
        ))
        rlc = sim.add(RlcModel("rlc"))
        firmware_b = sim.add(FastDynMailboxSlave(
            "firmware_b", guests["b"][0], guests["b"][1],
            exact=exact, guard=0 if exact else "1ms", low=0.0, high=3.3,
        ))

        # A actuates. Both read. B's pin is deliberately left unconnected, so
        # B cannot influence the circuit -- which is what makes anything B
        # observes attributable to A.
        sim.connect(firmware_a["pin"], rlc["supply"])
        sim.connect(rlc["voltage"], firmware_a["sensor"])
        sim.connect(rlc["voltage"], firmware_b["sensor"])

        with sim:
            print("compiled federation")
            print("-" * 78)
            print(sim.explain(), end="")
            print()

            print("A actuates, the circuit responds, B observes")
            print("-" * 78)
            print(f"{'window':>6}  {'tempo now':>11}  {'A pin':>6}  {'capacitor':>10}"
                  f"   samples")
            window = 0
            window_rows: list[dict] = []
            sample_rows: list[dict] = []
            previous = {"firmware_a": 0, "firmware_b": 0}
            while True:
                more = sim.step()
                shown = []
                for participant, slave in ((firmware_a, slaves[0]), (firmware_b, slaves[1])):
                    for index, level, mv in slave.new_samples():
                        shown.append(f"{participant.name}#{index}={mv}mV")
                        sample_rows.append({
                            "instance": participant.name, "index": index,
                            "level": level, "millivolts": mv,
                            "from_ns": previous[participant.name],
                            "at_ns": participant.guest_time,
                        })
                    previous[participant.name] = participant.guest_time
                window_rows.append({
                    "window": window, "tempo_now_ns": sim.now,
                    "guest_a_ns": firmware_a.guest_time,
                    "guest_b_ns": firmware_b.guest_time,
                    "pin_volts": sim.value("firmware_a.pin"),
                    "capacitor_volts": rlc.voltage,
                })
                if shown or window % 15 == 0 or not more:
                    print(f"{window:>6}  {tempo.format_duration(sim.now):>11}  "
                          f"{sim.value('firmware_a.pin'):>6.2f}  "
                          f"{rlc.voltage:>8.4f} V   " + ("  ".join(shown) or "-"))
                window += 1
                if not more:
                    break

            print()
            print("result")
            print("-" * 78)
            print(f"  tempo logical time     {tempo.format_duration(sim.now)}")
            for participant in (firmware_a, firmware_b):
                print(f"  {participant.mailbox_report()}")
            print(f"  {rlc.report()}")
            print(f"  federation finished    {sim.finished}")

            # The claim this demo exists to support.
            b_reads = [r["millivolts"] for r in sample_rows
                       if r["instance"] == "firmware_b"]
            print()
            print("did B observe A?")
            print("-" * 78)
            print(f"  firmware_b's pin is unconnected, so B cannot drive the circuit.")
            print(f"  firmware_b read: {b_reads if b_reads else 'nothing yet'}")
            if len(b_reads) >= 2 and len(set(b_reads)) > 1:
                print("  Those values changed over the run, and the only thing that")
                print("  could have changed them is firmware_a's pin, through the")
                print("  circuit. That is interaction, not just a shared clock.")
            elif b_reads:
                print("  B has not yet read two different values -- extend --end.")

            chain = causal_chain(sim)
            if len(chain) == 4:
                print()
                print("one command's journey, recovered from the trace")
                print("-" * 78)
                for line in chain:
                    print(line)
                print()
                print("  Four records, three participants, one logical timeline. The")
                print("  gaps are the connection delays -- the coupling is explicit,")
                print("  so the latency from actuation to observation is a property of")
                print("  the compiled plan rather than an accident of scheduling.")
            elif chain:
                print()
                print(f"  (only {len(chain)}/4 links of the chain appeared; "
                      "extend --end)")

            logical_reached = sim.now
            quantum_ns = sim.plan.quantum

        if args.save:
            from rlc_plot import plot_run, save_run

            out = Path(args.save)
            out.mkdir(parents=True, exist_ok=True)
            trace_csv = out / "world_rlc.csv"
            with trace_csv.open("w") as handle:
                handle.write("time_ns,rlc.output_voltage,rlc.current\n")
                for time_ns, volts, amps in rlc.trace:
                    handle.write(f"{time_ns},{volts},{amps}\n")
            meta = {
                "demo": "rlc_shared",
                "instances": ["rlc"],
                "samplers": ["firmware_a", "firmware_b"],
                "shared_circuit": True,
                "owner_of_physics": "tempo",
                "end_time_ns": tempo.parse_duration(args.end),
                "quantum_ns": quantum_ns,
                "guard_ns": firmware_a.guard,
                "exact": exact,
                "logical_time_reached_ns": logical_reached,
            }
            saved = save_run(out, meta, window_rows, sample_rows, {"rlc": trace_csv})
            print(f"\nsaved this run to {saved}/")
            if args.plot:
                try:
                    print(f"  wrote {plot_run(saved)}")
                except (ImportError, ValueError) as error:
                    print(f"  could not plot: {error}", file=sys.stderr)

    except (RuntimeError, TimeoutError, FileNotFoundError, tempo.TempoError) as error:
        print(f"\nerror: {error}", file=sys.stderr)
        return 1
    finally:
        for slave in slaves:
            slave.__exit__(None, None, None)
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
