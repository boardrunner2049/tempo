#!/usr/bin/env python3
"""The RLC physics demo, with tempo owning the clock.

FastDyn's own RLC demo has the firmware toggle a GPIO pin that drives an RLC
circuit's supply, then read the capacitor back through an analog input. The
circuit is an FMI 3 model; the pins are firmware functions bound to world
virtuals. FastDyn drives all of it, at whatever speed the host allows.

Here tempo owns the clock instead. The guest executes only the virtual time
tempo grants, and because the world plugin advances physics *on access* --
each pin callback brings the circuit up to the guest's current virtual time --
tempo transitively owns the physics clock too. The circuit can never run ahead
of what tempo granted.

So there are three clocks that have to agree, and this demo shows them
agreeing:

    tempo's logical time   <-- the authority
    the guest's virtual time (QMP budget, granted in slices)
    the RLC model's time    (advanced on access, from guest time)

Run it:

    python examples/fastdyn/rlc_demo.py                 # spawns the slave
    python examples/fastdyn/rlc_demo.py --no-spawn      # attach to your own

Expect a couple of minutes: the firmware busy-waits between samples and icount
charges virtual time per instruction, so a virtual millisecond costs seconds
of host time. `--end 45ms` runs long enough to see the pin go low and the
capacitor discharge, at maybe five minutes.
"""

from __future__ import annotations

import argparse
import csv
import os
import re
import signal
import subprocess
import sys
import time
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))

import tempo
from fastdyn_slave import FASTDYN_ROOT, FastDynSlave
from tempo import Mock, Simulation

def kill_by_socket(socket_path: str) -> int:
    """Kill any QEMU still holding `socket_path`. Returns how many were killed.

    Killing the slave's process group should be enough, but a re-parented QEMU
    survives it -- and a stray one keeps the socket open, so the next run
    attaches to a guest that has already been driven and is refused. Matching
    on the socket path keeps this from touching anyone else's QEMU.
    """
    killed = 0
    for entry in Path("/proc").iterdir():
        if not entry.name.isdigit():
            continue
        try:
            cmdline = (entry / "cmdline").read_bytes().decode("utf-8", "replace")
        except OSError:
            continue
        if "qemu-system" in cmdline and socket_path in cmdline:
            try:
                os.kill(int(entry.name), signal.SIGTERM)
                killed += 1
            except (ProcessLookupError, PermissionError):
                pass
    return killed


CONFIG = Path(__file__).resolve().parent / "rlc_slave.toml"
SOCKET = "/tmp/tempo-rlc-slave.qmp"
WORK_DIR = "fastdyn_work_tempo_rlc"

#: "     0  1      1106 mV" -- sample index, pin level, capacitor millivolts.
SAMPLE = re.compile(r"^\s*(\d+)\s+([01])\s+(-?\d+)\s+mV\s*$")


class Slave:
    """A FastDyn slave process, with its semihosting output captured.

    The two-terminal arrangement is what FastDyn documents, but for this demo
    the guest's own output is part of the result -- the firmware's samples have
    to be attributed to the tempo window they appeared in. So the demo owns the
    process.
    """

    def __init__(self, root: Path, config: Path, work_dir: str, log: Path,
                 socket_path: str | None = None) -> None:
        self.root = root
        self.config = config
        self.work_dir = work_dir
        self.log = log
        self.socket_path = socket_path
        self.process: subprocess.Popen | None = None
        self._offset = 0

    def __enter__(self) -> "Slave":
        binary = self.root / "fastdyn-env" / "bin" / "fastdyn"
        if not binary.is_file():
            raise FileNotFoundError(
                f"no fastdyn entry point at {binary}. Set FASTDYN_ROOT to the "
                "FastDyn checkout."
            )
        self.log.write_text("")
        handle = self.log.open("w")
        # Own the process group, so a stuck QEMU goes away with the demo
        # instead of outliving it and holding the socket.
        self.process = subprocess.Popen(
            [str(binary), "run", "-c", str(self.config), "-o", self.work_dir],
            cwd=str(self.root),
            stdout=handle,
            stderr=subprocess.STDOUT,
            start_new_session=True,
        )
        return self

    def __exit__(self, *_exc) -> None:
        if self.process is None:
            return
        if self.process.poll() is None:
            try:
                os.killpg(os.getpgid(self.process.pid), signal.SIGTERM)
            except (ProcessLookupError, PermissionError):  # pragma: no cover
                self.process.terminate()
            try:
                self.process.wait(timeout=15)
            except subprocess.TimeoutExpired:  # pragma: no cover
                os.killpg(os.getpgid(self.process.pid), signal.SIGKILL)
        self.process = None
        if self.socket_path:
            kill_by_socket(self.socket_path)

    def wait_for_socket(self, path: str, timeout: float = 60.0) -> None:
        self.socket_path = path
        deadline = time.monotonic() + timeout
        while time.monotonic() < deadline:
            if Path(path).exists():
                return
            if self.process is not None and self.process.poll() is not None:
                raise RuntimeError(
                    f"the slave exited with code {self.process.returncode} before "
                    f"opening {path}. Its output:\n\n{self.tail(20)}"
                )
            time.sleep(0.2)
        raise TimeoutError(f"the slave never opened {path} within {timeout:g}s")

    def new_samples(self) -> list[tuple[int, int, int]]:
        """Firmware samples printed since the last call."""
        out = []
        with self.log.open() as handle:
            handle.seek(self._offset)
            for line in handle:
                match = SAMPLE.match(line)
                if match:
                    out.append(
                        (int(match.group(1)), int(match.group(2)), int(match.group(3)))
                    )
            self._offset = handle.tell()
        return out

    def tail(self, lines: int) -> str:
        try:
            return "\n".join(self.log.read_text().splitlines()[-lines:])
        except OSError:  # pragma: no cover
            return "(no output)"

    def check_world_bound(self) -> None:
        """The world plugin is self-enabling at build time, so a plugin built
        without it fails at run time with an unbound callback rather than at
        configuration time."""
        text = self.log.read_text()
        if "not found in registry" in text:
            raise RuntimeError(
                "the world callbacks are not bound: this FastDyn plugin was "
                "built without tools/world.\n"
                f"{CONFIG.name} points at build-world/libfastdyn.so; check that "
                "it exists and was built with tools/world present."
            )


def read_world_trace(path: Path) -> list[tuple[int, float, float]]:
    """The world plugin's own record of the physics: time, voltage, current."""
    if not path.is_file():
        return []
    rows = []
    with path.open() as handle:
        for row in csv.DictReader(handle):
            try:
                rows.append(
                    (
                        int(row["time_ns"]),
                        float(row["rlc.output_voltage"]),
                        float(row["rlc.current"]),
                    )
                )
            except (KeyError, ValueError):
                continue
    return rows


def voltage_at(rows, when_ns: int) -> float | None:
    """The last recorded capacitor voltage at or before `when_ns`."""
    value = None
    for time_ns, volts, _current in rows:
        if time_ns > when_ns:
            break
        value = volts
    return value


def build(socket_path: str, end: str, quantum: str, guard: str):
    sim = Simulation(end_time=end, quantum=quantum, trace=True)
    firmware = sim.add(FastDynSlave("firmware", socket_path, guard=guard))
    # A second participant on the same clock, so the guest is scheduled
    # alongside something rather than being the whole federation.
    monitor = sim.add(
        Mock(
            "monitor",
            echo=True,
            inputs={"guest_time": "int64", "overshoot": "int64"},
            outputs={"seen_time": "int64", "seen_overshoot": "int64"},
        )
    )
    sim.connect(firmware["guest_time"], monitor["guest_time"])
    sim.connect(firmware["overshoot"], monitor["overshoot"])
    return sim, firmware


def main(argv: list[str] | None = None) -> int:
    parser = argparse.ArgumentParser(description=__doc__.split("\n")[0])
    parser.add_argument("--end", default="20ms", help="logical end time (default: %(default)s)")
    parser.add_argument("--quantum", default="5ms", help="communication window (default: %(default)s)")
    parser.add_argument("--guard", default="500us",
                        help="how early to stop, absorbing the guest's overshoot")
    parser.add_argument("--socket", default=SOCKET, help="QMP socket path")
    parser.add_argument("--no-spawn", action="store_true",
                        help="attach to a slave you started yourself")
    parser.add_argument("--exact", action="store_true",
                        help="use FastDyn exact_budget_stop: the guest halts "
                             "precisely on each deadline, so no guard band is "
                             "needed and the quantum has no floor")
    parser.add_argument("--keep-log", action="store_true",
                        help="print the slave's full output at the end")
    parser.add_argument("--save", metavar="DIR", default="rlc_run",
                        help="write the run's data here (default: %(default)s)")
    parser.add_argument("--plot", action="store_true",
                        help="also render a plot (needs matplotlib)")
    args = parser.parse_args(argv)

    log = Path("/tmp/tempo-rlc-slave.log")
    window_rows: list[dict] = []
    sample_rows: list[dict] = []
    logical_reached = 0

    if args.no_spawn:
        if not Path(args.socket).exists():
            print(
                f"No slave at {args.socket}. Start one with:\n\n"
                f"    cd {FASTDYN_ROOT}\n"
                f"    ./fastdyn-env/bin/fastdyn run -c {CONFIG} -o {WORK_DIR}\n",
                file=sys.stderr,
            )
            return 2
        slave = None
    else:
        config = CONFIG
        if args.exact:
            config = Path("/tmp/tempo-rlc-slave-exact.toml")
            config.write_text(
                CONFIG.read_text().replace(
                    "stop_on_start = true",
                    "stop_on_start = true\nexact_budget_stop = true")
            )
        slave = Slave(FASTDYN_ROOT, config, WORK_DIR, log)

    try:
        if slave is not None:
            slave.__enter__()
            print(f"spawned the slave; waiting for {args.socket}")
            slave.wait_for_socket(args.socket)
            slave.check_world_bound()
            print("world plugin bound: the RLC circuit is live\n")

        sim, firmware = build(args.socket, args.end, args.quantum, args.guard)
        with sim:
            print("compiled federation")
            print("-" * 78)
            print(sim.explain(), end="")
            print()

            print("tempo grants time; the firmware and the circuit follow")
            print("-" * 78)
            print(f"{'window':>6}  {'tempo now':>11}  {'guest':>12}  "
                  f"{'overshoot':>10}  firmware samples (pin, capacitor)")
            window = 0
            window_rows: list[dict] = []
            sample_rows: list[dict] = []
            previous_time = 0
            while True:
                more = sim.step()
                samples = slave.new_samples() if slave is not None else []
                window_rows.append({"window": window, "tempo_now_ns": sim.now,
                                    "guest_ns": firmware.guest_time})
                for index, level, mv in samples:
                    sample_rows.append({
                        "instance": "rlc", "index": index, "level": level,
                        "millivolts": mv, "from_ns": previous_time,
                        "at_ns": firmware.guest_time,
                    })
                previous_time = firmware.guest_time
                described = (
                    "  ".join(f"#{i} pin={lvl} {mv} mV" for i, lvl, mv in samples)
                    or "-"
                )
                print(
                    f"{window:>6}  {tempo.format_duration(sim.now):>11}  "
                    f"{firmware.guest_time:>12}  {firmware.overshoot_max:>10}  "
                    f"{described}"
                )
                window += 1
                if not more:
                    break

            print()
            print("result")
            print("-" * 78)
            logical_reached = sim.now
            print(f"  tempo logical time     {tempo.format_duration(sim.now)}")
            print(f"  guest virtual time     {firmware.guest_time} ns")
            print(f"  federation finished    {sim.finished}")
            print(f"  {firmware.report()}")

        # The world plugin's own record, at 100 us -- far finer than the
        # firmware's sampling, which is the point of recording it.
        trace_path = FASTDYN_ROOT / WORK_DIR / "run-artifacts" / "world" / "rlc_trace.csv"
        rows = read_world_trace(trace_path)
        if rows:
            print()
            print("the physics, from the world plugin's own trace")
            print("-" * 78)
            print(f"  {len(rows)} rows, {rows[0][0]} ns to {rows[-1][0]} ns")
            print(f"  {'time':>12}  {'capacitor':>10}  {'current':>10}")
            step = max(1, len(rows) // 12)
            for time_ns, volts, current in rows[::step]:
                print(f"  {time_ns:>12}  {volts:>8.3f} V  {current:>8.4f} A")
            final = rows[-1]
            print(f"  {'final':>12}  {final[1]:>8.3f} V  {final[2]:>8.4f} A")
            print()
            print("  The circuit's last recorded instant is at or before the guest's")
            print("  virtual time, which is at or before tempo's logical time. Three")
            print("  clocks, one authority.")
        else:
            print(f"\n(no world trace at {trace_path})")

        if args.save:
            from rlc_plot import plot_run, save_run

            meta = {
                "demo": "rlc",
                "instances": ["rlc"],
                "end_time_ns": tempo.parse_duration(args.end),
                "quantum_ns": tempo.parse_duration(args.quantum),
                "guard_ns": firmware.guard,
                "exact": bool(args.exact),
                "logical_time_reached_ns": logical_reached,
                "guests": {
                    "rlc": {
                        "slices": firmware.slices,
                        "granted_ns": firmware.granted_ns,
                        "guest_time_ns": firmware.guest_time,
                        "overshoot_max_ns": firmware.overshoot_max,
                    }
                },
            }
            out = save_run(args.save, meta, window_rows, sample_rows, {"rlc": trace_path})
            print(f"\nsaved this run to {out}/")
            print(f"  replot later with:  python examples/fastdyn/rlc_plot.py {out}")
            if args.plot:
                try:
                    image = plot_run(out)
                    print(f"  wrote {image}")
                except (ImportError, ValueError) as error:
                    print(f"  could not plot: {error}", file=sys.stderr)

        if args.keep_log and slave is not None:
            print("\nslave output")
            print("-" * 78)
            print(slave.tail(40))

    except (RuntimeError, TimeoutError, FileNotFoundError, tempo.TempoError) as error:
        print(f"\nerror: {error}", file=sys.stderr)
        return 1
    finally:
        if slave is not None:
            slave.__exit__(None, None, None)
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
