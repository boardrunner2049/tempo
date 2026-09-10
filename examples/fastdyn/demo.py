#!/usr/bin/env python3
"""Drive FastDyn as a co-simulation slave from tempo.

    tempo scheduler  (owns logical time)
         |
         +-- firmware : FastDyn/QEMU, granted virtual time over QMP
         |
         +-- monitor  : an ordinary tempo participant on the same clock

FastDyn already ships a master client that grants fixed slices in a loop. What
tempo adds is that the firmware becomes *one participant among several* on a
shared logical clock: the scheduler decides the horizon, other participants
advance to the same instant, values cross compiled ports, and one trace
records all of it in logical-time order.

The firmware publishes two real measurements into the federation -- the
virtual time it actually reached, and how far past its deadline the last slice
ran -- so the monitor is consuming genuine data from a real QEMU rather than
something invented for the demo.

A note on wall time. The demo firmware busy-waits between samples, and under
`icount` every instruction costs virtual time, so a virtual millisecond can
take seconds of host time. The defaults here are deliberately modest --
20 ms of logical time -- because the limit in practice is the host, not the
scheduler. `--fake` runs the same federation in milliseconds.

Run against a real slave (two terminals):

    # terminal 1, in the FastDyn tree
    ./fastdyn-env/bin/fastdyn run -c configs/cosim_slave.toml -o fastdyn_work_cosim

    # terminal 2, here
    python examples/fastdyn/demo.py

Run with no FastDyn at all, against the fake budget server:

    python examples/fastdyn/demo.py --fake
"""

from __future__ import annotations

import argparse
import sys
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))

import tempo
from fastdyn_slave import FASTDYN_ROOT, FastDynSlave
from tempo import EventType, Mock, Simulation


def build(
    qmp_socket: str,
    end_time: str,
    quantum: str,
    guard: str,
    verbose: bool,
) -> tuple[Simulation, FastDynSlave, Mock]:
    sim = Simulation(end_time=end_time, quantum=quantum, trace=True)

    firmware = sim.add(
        FastDynSlave("firmware", qmp_socket, guard=guard, verbose=verbose)
    )

    # An ordinary participant, to show that the firmware is scheduled alongside
    # others rather than being the whole federation. `echo` copies each input
    # to the output of the same index, which is enough to prove the values
    # really crossed the ports.
    monitor = sim.add(
        Mock(
            "monitor",
            echo=True,
            inputs={"guest_time": "int64", "overshoot": "int64"},
            outputs={"seen_time": "int64", "seen_overshoot": "int64"},
        )
    )

    # The default connection delay is the quantum, which is what keeps the
    # fixed-window policy sound: a value produced anywhere inside a window
    # cannot be needed inside that same window.
    sim.connect(firmware["guest_time"], monitor["guest_time"])
    sim.connect(firmware["overshoot"], monitor["overshoot"])
    return sim, firmware, monitor


def main(argv: list[str] | None = None) -> int:
    parser = argparse.ArgumentParser(description=__doc__.split("\n")[0])
    parser.add_argument(
        "--socket",
        default="/tmp/fastdyn-cosim.qmp",
        help="the slave's QMP socket (default: %(default)s)",
    )
    parser.add_argument("--end", default="20ms", help="logical end time (default: %(default)s)")
    parser.add_argument("--quantum", default="5ms", help="communication window (default: %(default)s)")
    parser.add_argument(
        "--guard",
        default="500us",
        help="how early to stop, to absorb the guest's overshoot (default: %(default)s)",
    )
    parser.add_argument(
        "--fake",
        action="store_true",
        help="run against a built-in fake budget server instead of a real FastDyn",
    )
    parser.add_argument("--verbose", action="store_true", help="print every slice")
    args = parser.parse_args(argv)

    fake = None
    socket_path = args.socket
    if args.fake:
        from fake_slave import FakeSlave

        socket_path = "/tmp/tempo-fastdyn-fake.qmp"
        fake = FakeSlave(socket_path)
        fake.start()
        print(f"using the fake budget server at {socket_path}\n")
    elif not Path(socket_path).exists():
        # Fail here rather than compiling a federation, printing it, and then
        # blocking for the connect timeout: a missing slave is a setup
        # mistake, and the fix belongs on screen before the noise.
        print(
            f"No FastDyn slave is listening at {socket_path}.\n"
            "\n"
            "This demo does not launch FastDyn; it attaches to a guest that is\n"
            "already waiting for a master. Start one in another terminal:\n"
            "\n"
            f"    cd {FASTDYN_ROOT}\n"
            "    ./fastdyn-env/bin/fastdyn run -c configs/cosim_slave.toml \\\n"
            "        -o fastdyn_work_cosim\n"
            "\n"
            "then run this again. The guest must be freshly started: its budget\n"
            "only moves forward, so a slave that has already been driven cannot\n"
            "be rewound to logical time zero.\n"
            "\n"
            "Expect minutes of wall time -- the demo firmware busy-waits and\n"
            "icount charges virtual time per instruction. To see the same\n"
            "federation run in milliseconds against a fake budget server:\n"
            "\n"
            "    python examples/fastdyn/demo.py --fake",
            file=sys.stderr,
        )
        return 2

    try:
        sim, firmware, monitor = build(
            socket_path, args.end, args.quantum, args.guard, args.verbose
        )
        with sim:
            print("compiled federation")
            print("-" * 74)
            print(sim.explain(), end="")
            print()

            sim.run()

            print("result")
            print("-" * 74)
            print(f"  logical time reached   {tempo.format_duration(sim.now)}")
            print(f"  guest virtual time     {firmware.guest_time} ns")
            print(f"  monitor saw            {sim.value('monitor.seen_time')} ns")
            print(f"  federation finished    {sim.finished}")
            print()
            print(f"  {firmware.report()}")
            print()

            print("scheduler")
            print("-" * 74)
            for key, value in sim.stats.items():
                print(f"  {key:<18} {value}")
            print()

            # Every window shows up here: the scheduler granting time, the
            # firmware stopping short of it, and the values crossing.
            print("what the scheduler did, in logical time")
            print("-" * 74)
            names = [p.name for p in sim.plan.participants]
            wanted = {
                EventType.PARTICIPANT_RUN,
                EventType.PARTICIPANT_STOP,
                EventType.ROUTE_DELIVER,
            }
            for event in sim.trace:
                if event.type not in wanted:
                    continue
                who = names[event.participant] if event.participant < len(names) else "-"
                detail = ""
                if event.type == EventType.PARTICIPANT_RUN:
                    detail = f"granted until {tempo.format_duration(event.arg1)}"
                elif event.type == EventType.PARTICIPANT_STOP:
                    detail = f"stopped, reason={tempo.StopReason(event.arg0).name.lower()}"
                else:
                    detail = f"received on connection {event.arg0}"
                print(
                    f"  {tempo.format_duration(event.time):>10}  {who:<9} "
                    f"{event.type_name:<18} {detail}"
                )
    except (ImportError, RuntimeError, tempo.TempoError) as error:
        print(f"\nerror: {error}", file=sys.stderr)
        return 1
    finally:
        if fake is not None:
            fake.close()
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
