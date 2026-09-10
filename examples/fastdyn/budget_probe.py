#!/usr/bin/env python3
"""Measure the precision of FastDyn's QMP virtual-time budget.

Grants a fixed slice repeatedly and reports, for each one, the cumulative
deadline the guest was given (`totalbudget`) against the virtual time it
actually reached (`currenttime`). The difference is the overshoot.

This exists to make the numbers in `fastdyn-request-exact-stop.md`
reproducible, and it deliberately uses FastDyn's own `BudgetMaster` rather
than tempo, so nothing about tempo is in the measurement path.

    # default: 40 slices of 500 us
    python examples/fastdyn/budget_probe.py

    # bigger slices, and with the host saturated
    python examples/fastdyn/budget_probe.py --slice 2ms --slices 20 --load

Needs a FastDyn checkout (FASTDYN_ROOT, default ../fastdyn) with
build-world/libfastdyn.so and the patched QEMU.
"""

from __future__ import annotations

import argparse
import os
import signal
import statistics
import subprocess
import sys
import time
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))

from fastdyn_slave import FASTDYN_ROOT, load_budget_master
from tempo import format_duration, parse_duration

CONFIG = Path(__file__).resolve().parent / "rlc_slave.toml"
SOCKET = "/tmp/tempo-budget-probe.qmp"


def write_config(destination: Path, exact: bool = False) -> None:
    text = CONFIG.read_text()
    text = text.replace("/tmp/tempo-rlc-slave.qmp", SOCKET)
    text = text.replace("/tmp/tempo-rlc-slave.ram", "/tmp/tempo-budget-probe.ram")
    if exact:
        # Halt precisely on each deadline instead of at the first block
        # boundary after it. FastDyn >= the exact-stop change; see
        # fastdyn-response-exact-stop.md.
        text = text.replace("stop_on_start = true",
                            "stop_on_start = true\nexact_budget_stop = true")
    destination.write_text(text)


def main(argv: list[str] | None = None) -> int:
    parser = argparse.ArgumentParser(description=__doc__.split("\n")[0])
    parser.add_argument("--slice", default="500us", help="virtual time per slice")
    parser.add_argument("--slices", type=int, default=40, help="how many slices")
    parser.add_argument("--load", action="store_true",
                        help="saturate the host with busy loops while measuring")
    parser.add_argument("--exact", action="store_true",
                        help="set exact_budget_stop = true, so the guest halts "
                             "precisely on each deadline")
    parser.add_argument("--verbose", action="store_true", help="print every slice")
    args = parser.parse_args(argv)

    slice_ns = parse_duration(args.slice)
    BudgetMaster, CosimError = load_budget_master()

    config = Path("/tmp/tempo-budget-probe.toml")
    write_config(config, exact=args.exact)
    Path(SOCKET).unlink(missing_ok=True)

    binary = FASTDYN_ROOT / "fastdyn-env" / "bin" / "fastdyn"
    if not binary.is_file():
        print(f"no fastdyn at {binary}; set FASTDYN_ROOT", file=sys.stderr)
        return 2

    slave = subprocess.Popen(
        [str(binary), "run", "-c", str(config), "-o", "fastdyn_work_budget_probe"],
        cwd=str(FASTDYN_ROOT),
        stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL,
        start_new_session=True,
    )
    loaders: list[subprocess.Popen] = []
    try:
        for _ in range(150):
            if Path(SOCKET).exists():
                break
            time.sleep(0.2)
        if not Path(SOCKET).exists():
            print(f"the slave never opened {SOCKET}", file=sys.stderr)
            return 1

        if args.load:
            for _ in range(os.cpu_count() or 8):
                loaders.append(subprocess.Popen(
                    [sys.executable, "-c", "while True: pass"],
                    stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL))
            time.sleep(1.0)
            print(f"host loaded with {len(loaders)} busy loops")

        with BudgetMaster(SOCKET, slice_timeout=600) as master:
            if args.verbose:
                print(f"{'slice':>5} {'granted':>10} {'totalbudget':>13} "
                      f"{'currenttime':>13} {'overshoot':>10}")
            overshoots = []
            exact_budget = True
            expected_budget = 0
            for index in range(args.slices):
                master.run_slice(slice_ns)
                expected_budget += slice_ns
                overshoot = master.time_ns - master.budget_ns
                overshoots.append(overshoot)
                if master.budget_ns != expected_budget:
                    exact_budget = False
                if args.verbose:
                    print(f"{index:>5} {slice_ns:>10} {master.budget_ns:>13} "
                          f"{master.time_ns:>13} {overshoot:>10}")

        ordered = sorted(overshoots)
        n = len(ordered)
        print()
        print(f"slices          {n} x {format_duration(slice_ns)}"
              f"{'  (exact_budget_stop)' if args.exact else ''}"
              f"{'  (host loaded)' if args.load else ''}")
        print(f"min             {ordered[0]} ns")
        print(f"median          {statistics.median(ordered):.0f} ns")
        print(f"mean            {statistics.mean(ordered):.0f} ns")
        print(f"p90             {ordered[int(0.90 * (n - 1))]} ns")
        print(f"max             {ordered[-1]} ns")
        print(f"exact stops     {sum(1 for o in ordered if o == 0)}/{n}")
        print(f"overshoot as a fraction of the slice: "
              f"{statistics.median(ordered) / slice_ns:.1%} (median)")
        print()
        print(f"cumulative deadline honoured exactly: {'yes' if exact_budget else 'NO'}")
        print("  (totalbudget == the exact sum of grants after every slice)")
        print()
        if args.exact:
            if ordered[-1] == 0:
                print("Exact-stop mode: every slice landed on its deadline, so a")
                print("guard band is unnecessary and the quantum has no floor.")
            else:
                print("Exact-stop mode was requested but slices still overshot.")
                print("Check that the QEMU and plugin builds carry the option.")
        else:
            print("The deadline is detected exactly and the stop is delivered late:")
            print("the guest keeps retiring instructions between the virtual-clock")
            print("timer firing and the asynchronous vmstop landing. Re-run with")
            print("--exact to remove it. See fastdyn-request-exact-stop.md.")
    except CosimError as error:
        print(f"error: {error}", file=sys.stderr)
        return 1
    finally:
        for loader in loaders:
            loader.kill()
        if slave.poll() is None:
            try:
                os.killpg(os.getpgid(slave.pid), signal.SIGTERM)
                slave.wait(timeout=15)
            except (ProcessLookupError, subprocess.TimeoutExpired):
                try:
                    os.killpg(os.getpgid(slave.pid), signal.SIGKILL)
                except ProcessLookupError:
                    pass
        # A re-parented QEMU survives the group kill and keeps the socket, so
        # the next run would attach to an already-advanced guest.
        for entry in Path("/proc").iterdir():
            if not entry.name.isdigit():
                continue
            try:
                cmdline = (entry / "cmdline").read_bytes().decode("utf-8", "replace")
            except OSError:
                continue
            if "qemu-system" in cmdline and SOCKET in cmdline:
                try:
                    os.kill(int(entry.name), signal.SIGTERM)
                except (ProcessLookupError, PermissionError):
                    pass
        Path(SOCKET).unlink(missing_ok=True)
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
