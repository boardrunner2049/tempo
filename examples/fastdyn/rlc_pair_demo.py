#!/usr/bin/env python3
"""Two RLC guests on one tempo clock.

Two independent FastDyn instances, each running the same firmware against its
own copy of the same RLC model, both granted virtual time by one tempo
scheduler. The question this answers is what "synchronized by tempo" actually
buys, and where it stops.

    tempo scheduler  (one horizon per window)
         |
         +-- rlc_a : FastDyn/QEMU + its own RLC model
         +-- rlc_b : FastDyn/QEMU + its own RLC model

What holds:

  * **One logical time axis.** tempo picks a single horizon per window and
    neither guest may run past it. Logical time is the minimum over live
    participants, so neither can drift ahead of the other by more than a
    window.
  * **Identical physics as a function of guest virtual time.** icount makes
    guest execution a deterministic function of the budget granted, and the
    RLC model is deterministic, so the same virtual time gives the same
    capacitor voltage in both.

What does not hold, and this is the part worth seeing:

  * **The two guests need not stop at the same instant.** Each halts at a
    translation-block boundary at or after its own deadline, and the overshoot
    -- the instructions retired between the deadline timer firing and the stop
    landing -- varies independently. So the two can sit at different virtual
    times at the same window boundary, bounded by the guard band. If a firmware
    sample falls inside that gap, one guest has printed it and the other has
    not yet. Measured skew here: 0 ns at a 6 ms quantum, 116 us at 4 ms.

That is the distinction FastDyn's own documentation draws: guest execution is
deterministic, observation instants are not. tempo makes the *schedule*
deterministic; it cannot make a guest stop somewhere it cannot stop.

The two circuits are also independent -- they do not influence each other.
Coupling them needs one shared model, which means tempo owning the physics
rather than each FastDyn owning its own. See the README.

Run it:

    python examples/fastdyn/rlc_pair_demo.py

Expect several minutes. tempo's scheduler is single-threaded, so the two
guests are advanced one after the other inside each window -- deterministic,
but roughly twice the wall time of one guest.
"""

from __future__ import annotations

import argparse
import sys
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))

import tempo
from fastdyn_slave import FASTDYN_ROOT, FastDynSlave
from rlc_demo import Slave, read_world_trace, voltage_at
from rlc_plot import plot_run, save_run
from tempo import Simulation

TEMPLATE = Path(__file__).resolve().parent / "rlc_slave.toml"

# Literals in rlc_slave.toml that have to differ per instance, or the two
# guests fight over the same socket, RAM image, and trace file.
PER_INSTANCE = {
    "/tmp/tempo-rlc-slave.qmp": "/tmp/tempo-rlc-{name}.qmp",
    "/tmp/tempo-rlc-slave.ram": "/tmp/tempo-rlc-{name}.ram",
    '"rlc_trace.csv"': '"rlc_trace_{name}.csv"',
}


def instance_config(name: str, out_dir: Path, exact: bool = False) -> tuple[Path, str]:
    """Write a per-instance config, and return it with its socket path."""
    text = TEMPLATE.read_text()
    if exact:
        text = text.replace("stop_on_start = true",
                            "stop_on_start = true\nexact_budget_stop = true")
    for literal, pattern in PER_INSTANCE.items():
        if literal not in text:
            raise RuntimeError(
                f"{TEMPLATE.name} no longer contains {literal!r}; this demo "
                "rewrites that field per instance and cannot proceed blindly"
            )
        text = text.replace(literal, pattern.format(name=name))
    path = out_dir / f"rlc_slave_{name}.toml"
    path.write_text(text)
    return path, f"/tmp/tempo-rlc-{name}.qmp"


def main(argv: list[str] | None = None) -> int:
    parser = argparse.ArgumentParser(description="Two RLC guests on one tempo clock.")
    parser.add_argument("--end", default="12ms", help="logical end time (default: %(default)s)")
    parser.add_argument("--quantum", default="6ms", help="communication window (default: %(default)s)")
    parser.add_argument(
        "--guard",
        default="2ms",
        help="guard band per guest (default: %(default)s). Comfortably above "
             "the 0-200us overshoot band measured here, with margin for the "
             "rare outlier -- one 1.3ms overshoot was seen on a first slice "
             "and never reproduced. A breach aborts the run rather than being "
             "absorbed, so too small is loud rather than silently wrong.",
    )
    parser.add_argument("--names", default="a,b", help="instance names (default: %(default)s)")
    parser.add_argument("--exact", action="store_true",
                        help="use FastDyn exact_budget_stop: the guest halts "
                             "precisely on each deadline, so no guard band is "
                             "needed and the quantum has no floor")
    parser.add_argument("--save", metavar="DIR", default="rlc_pair_run",
                        help="write the run's data here (default: %(default)s)")
    parser.add_argument("--plot", action="store_true",
                        help="also render a plot (needs matplotlib)")
    args = parser.parse_args(argv)

    names = [n.strip() for n in args.names.split(",") if n.strip()]
    if len(names) < 2:
        print("give at least two instance names", file=sys.stderr)
        return 2

    scratch = Path("/tmp")
    slaves: list[Slave] = []
    window_rows: list[dict] = []
    sample_rows: list[dict] = []
    max_skew = 0
    worst_difference = None
    logical_reached = 0
    try:
        # --- bring up one FastDyn per instance ---
        sockets = {}
        for name in names:
            config, socket_path = instance_config(name, scratch, exact=args.exact)
            work_dir = f"fastdyn_work_tempo_rlc_{name}"
            log = scratch / f"tempo-rlc-{name}.log"
            slave = Slave(FASTDYN_ROOT, config, work_dir, log)
            slave.__enter__()
            slaves.append(slave)
            sockets[name] = (socket_path, work_dir)
            print(f"spawned slave {name!r}; waiting for {socket_path}")
        for name, slave in zip(names, slaves):
            slave.wait_for_socket(sockets[name][0])
            slave.check_world_bound()
        print("both guests are paused with their RLC circuits live\n")

        # --- one federation, one clock ---
        sim = Simulation(end_time=args.end, quantum=args.quantum, trace=True)
        guests = [
            sim.add(FastDynSlave(
                f"rlc_{name}", sockets[name][0],
                guard=0 if args.exact else args.guard, exact=args.exact,
            ))
            for name in names
        ]
        with sim:
            print("compiled federation")
            print("-" * 78)
            print(sim.explain(), end="")
            print()

            header = f"{'window':>6}  {'tempo now':>12}"
            for name in names:
                header += f"  {'guest ' + name:>13}"
            header += f"  {'skew':>9}   samples"
            print("one horizon per window; both guests advance toward it")
            print("-" * 78)
            print(header)

            window = 0
            max_skew = 0
            window_rows: list[dict] = []
            sample_rows: list[dict] = []
            previous_times: dict[str, int] = {}
            while True:
                more = sim.step()
                times = [g.guest_time for g in guests]
                skew = max(times) - min(times)
                max_skew = max(max_skew, skew)
                samples = []
                for name, slave, guest in zip(names, slaves, guests):
                    for index, level, mv in slave.new_samples():
                        samples.append(f"{name}#{index}={mv}mV")
                        # The window the sample was printed in. Its exact
                        # instant lies inside those bounds, and the plotter
                        # recovers it from the world trace.
                        sample_rows.append({
                            "instance": name, "index": index, "level": level,
                            "millivolts": mv,
                            "from_ns": previous_times.get(name, 0),
                            "at_ns": guest.guest_time,
                        })
                previous_times = dict(zip(names, times))
                row_data = {"window": window, "tempo_now_ns": sim.now, "skew_ns": skew}
                for name, value in zip(names, times):
                    row_data[f"guest_{name}_ns"] = value
                window_rows.append(row_data)
                row = f"{window:>6}  {tempo.format_duration(sim.now):>12}"
                for value in times:
                    row += f"  {value:>13}"
                row += f"  {skew:>9}   " + ("  ".join(samples) or "-")
                print(row)
                window += 1
                if not more:
                    break

            print()
            print("result")
            print("-" * 78)
            logical_reached = sim.now
            print(f"  tempo logical time     {tempo.format_duration(sim.now)}")
            for guest in guests:
                print(f"  {guest.report()}")
            print(f"  worst skew between guests: {max_skew} ns "
                  f"(guard band {guests[0].guard} ns)")
            print(f"  federation finished    {sim.finished}")

        # --- do the two circuits agree? ---
        traces = {}
        for name in names:
            work_dir = sockets[name][1]
            path = FASTDYN_ROOT / work_dir / "run-artifacts" / "world" / f"rlc_trace_{name}.csv"
            traces[name] = read_world_trace(path)
            if not traces[name]:
                print(f"\n(no world trace for {name} at {path})")

        if all(traces.values()) and len(names) >= 2:
            a, b = names[0], names[1]
            rows_a, rows_b = traces[a], traces[b]
            print()
            print("the two circuits, sampled on a common time axis")
            print("-" * 78)
            print(f"  {a}: {len(rows_a)} rows to {rows_a[-1][0]} ns    "
                  f"{b}: {len(rows_b)} rows to {rows_b[-1][0]} ns")
            print(f"  {'time':>12}  {'V(' + a + ')':>11}  {'V(' + b + ')':>11}  {'difference':>12}")

            horizon = min(rows_a[-1][0], rows_b[-1][0])
            worst = 0.0
            grid = [horizon * i // 10 for i in range(1, 11)]
            for when in grid:
                va, vb = voltage_at(rows_a, when), voltage_at(rows_b, when)
                if va is None or vb is None:
                    continue
                diff = abs(va - vb)
                worst = max(worst, diff)
                print(f"  {when:>12}  {va:>9.4f} V  {vb:>9.4f} V  {diff:>10.2e} V")
            worst_difference = worst
            print()
            print(f"  worst difference on the common axis: {worst:.3e} V")
            if worst < 1e-9:
                print("  The two circuits are identical to within floating point:")
                print("  same firmware, same model, same granted time -> same physics.")
            else:
                print("  The curves differ where the guests' stop points differ: each")
                print("  world advances on access to its own guest's virtual time, and")
                print("  those instants are not the same. The difference is bounded by")
                print("  how far the physics can move inside one guard band.")

            print()
            print("what this run does and does not establish")
            print("-" * 78)
            print("  guaranteed      one logical axis. tempo grants a single horizon per")
            print("                  window and logical time is the minimum over live")
            print("                  participants, so neither guest can pass the horizon")
            print("                  and skew between them is bounded by the guard band.")
            print(f"  observed        {max_skew} ns of skew, and physics agreeing to "
                  f"{worst:.1e} V.")
            print("  not guaranteed  that the skew stays at zero. Each guest halts at a")
            print("                  translation-block boundary at or after its deadline,")
            print("                  and the pause is serviced by that QEMU's main loop --")
            print("                  so a busy host moves the stop point. This same demo")
            print("                  at a 500us guard saw one guest overshoot by 800us,")
            print("                  and the adapter refused the run rather than let it")
            print("                  pass the horizon tempo had granted.")
            print("  out of scope    the two circuits are independent. Nothing here")
            print("                  couples them; that needs one shared model, which")
            print("                  means tempo owning the physics. See the README.")

        # --- keep the run, so it can be replotted without re-running QEMU ---
        if args.save:
            meta = {
                "demo": "rlc_pair",
                "instances": names,
                "end_time_ns": tempo.parse_duration(args.end),
                "quantum_ns": tempo.parse_duration(args.quantum),
                # The *effective* guard, which exact mode drives to zero --
                # not whatever --guard defaulted to.
                "guard_ns": guests[0].guard if guests else 0,
                "exact": bool(args.exact),
                "worst_skew_ns": max_skew,
                "worst_voltage_difference": worst_difference,
                "logical_time_reached_ns": logical_reached,
                "guests": {
                    g.name: {
                        "slices": g.slices,
                        "granted_ns": g.granted_ns,
                        "guest_time_ns": g.guest_time,
                        "overshoot_max_ns": g.overshoot_max,
                    }
                    for g in guests
                },
            }
            trace_paths = {
                name: FASTDYN_ROOT / sockets[name][1] / "run-artifacts" / "world"
                / f"rlc_trace_{name}.csv"
                for name in names
            }
            out = save_run(args.save, meta, window_rows, sample_rows, trace_paths)
            print(f"\nsaved this run to {out}/")
            print(f"  replot later with:  python examples/fastdyn/rlc_plot.py {out}")
            if args.plot:
                try:
                    image = plot_run(out)
                    print(f"  wrote {image}")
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
