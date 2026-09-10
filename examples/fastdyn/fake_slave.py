"""A fake FastDyn slave: the QMP budget protocol, without QEMU.

FastDyn's own protocol tests run against a fake QMP server, and the same trick
is useful here for two reasons: the demo stays runnable on a machine with no
FastDyn build, and the awkward cases -- a large overshoot, the firmware
finishing mid-slice -- can be produced on demand instead of waited for.

The behaviour modelled is what a real guest was measured doing, not what the
prose says loosely:

* ``total_budget`` is the sum of everything granted, and the guest stops at the
  first translation-block boundary at or after it. So an individual slice can
  run long, but cumulative virtual time tracks the grants rather than drifting.
* ``run-for`` is asynchronous: it emits ``RESUME``, returns immediately with
  the time *before* the slice, and emits ``STOP`` when the slice ends.
* ``query-budget`` reports where the guest actually stopped.

The overshoot sequence is a fixed list rather than a random draw, so a test
that depends on it stays reproducible.
"""

from __future__ import annotations

import json
import os
import socket
import threading

#: Overshoots measured from a real run of configs/cosim_slave.toml at 20 ms
#: slices, in nanoseconds. Cycled through, so the fake is as uneven as the
#: real thing.
MEASURED_OVERSHOOTS = (0, 161952, 0, 99936, 92096, 99936, 33568, 0)


class FakeSlave:
    """A QMP budget server on a Unix socket.

    Use as a context manager; the socket path is available as
    :attr:`qmp_socket` once entered.
    """

    def __init__(
        self,
        qmp_socket: str,
        *,
        overshoots=MEASURED_OVERSHOOTS,
        shutdown_at_ns: int | None = None,
        start_time_ns: int = 0,
    ) -> None:
        self.qmp_socket = qmp_socket
        self.overshoots = tuple(overshoots)
        self.shutdown_at_ns = shutdown_at_ns
        self.total_budget = 0
        self.current_time = start_time_ns
        self.slices = 0
        #: Grants whose new deadline landed at or behind the guest's current
        #: time. A real guest never emits another STOP in that case and the
        #: master hangs, so this is counted rather than tolerated.
        self.exhausted_grants = 0
        self._server: socket.socket | None = None
        self._thread: threading.Thread | None = None
        self._stop = threading.Event()

    # --- lifecycle --------------------------------------------------------

    def __enter__(self) -> "FakeSlave":
        self.start()
        return self

    def __exit__(self, *_exc) -> None:
        self.close()

    def start(self) -> None:
        if os.path.exists(self.qmp_socket):
            os.unlink(self.qmp_socket)
        self._server = socket.socket(socket.AF_UNIX)
        self._server.bind(self.qmp_socket)
        self._server.listen(1)
        self._thread = threading.Thread(target=self._serve, daemon=True)
        self._thread.start()

    def close(self) -> None:
        self._stop.set()
        if self._server is not None:
            try:
                self._server.close()
            except OSError:
                pass
            self._server = None
        if self._thread is not None:
            self._thread.join(timeout=5.0)
            self._thread = None
        if os.path.exists(self.qmp_socket):
            try:
                os.unlink(self.qmp_socket)
            except OSError:
                pass

    # --- the protocol -----------------------------------------------------

    def _serve(self) -> None:
        try:
            self._server.settimeout(0.1)
            while not self._stop.is_set():
                try:
                    connection, _ = self._server.accept()
                except (socket.timeout, OSError):
                    continue
                with connection:
                    self._session(connection)
        except Exception:  # pragma: no cover - the thread must not take the process down
            pass

    def _session(self, connection: socket.socket) -> None:
        stream = connection.makefile("rw")
        # QMP greeting, as QEMU sends it.
        self._send(stream, {"QMP": {"version": {"qemu": {"major": 8}}, "capabilities": []}})

        while not self._stop.is_set():
            line = stream.readline()
            if not line:
                return
            try:
                request = json.loads(line)
            except json.JSONDecodeError:
                self._send(stream, {"error": {"class": "GenericError", "desc": "bad json"}})
                continue

            command = request.get("execute")
            arguments = request.get("arguments", {})

            if command == "qmp_capabilities":
                self._send(stream, {"return": {}})
            elif command == "query-status":
                self._send(stream, {"return": {"status": "paused", "running": False}})
            elif command == "query-budget":
                self._send(stream, {"return": self._budget()})
            elif command == "run-for":
                self._run_for(stream, int(arguments.get("budget", 0)))
            else:
                self._send(
                    stream,
                    {"error": {"class": "CommandNotFound", "desc": f"no {command}"}},
                )

    def _budget(self) -> dict:
        return {"totalbudget": self.total_budget, "currenttime": self.current_time}

    def _run_for(self, stream, budget: int) -> None:
        if budget <= 0:
            self._send(
                stream, {"error": {"class": "GenericError", "desc": "budget must be positive"}}
            )
            return

        self.total_budget += budget
        # The reply carries the time *before* the slice, which is exactly the
        # trap a master falls into if it does not wait for STOP.
        self._send(stream, {"event": "RESUME"})
        self._send(stream, {"return": self._budget()})

        if self.total_budget <= self.current_time:
            self.exhausted_grants += 1

        overshoot = self.overshoots[self.slices % len(self.overshoots)] if self.overshoots else 0
        self.slices += 1
        reached = max(self.total_budget, self.current_time) + overshoot

        if self.shutdown_at_ns is not None and reached >= self.shutdown_at_ns:
            # The firmware ran to completion inside this slice.
            self.current_time = self.shutdown_at_ns
            self._send(stream, {"event": "SHUTDOWN", "data": {"guest": True}})
            return

        self.current_time = reached
        self._send(stream, {"event": "STOP"})

    @staticmethod
    def _send(stream, message: dict) -> None:
        stream.write(json.dumps(message) + "\n")
        stream.flush()
