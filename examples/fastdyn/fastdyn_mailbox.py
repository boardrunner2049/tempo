"""A FastDyn guest that exchanges values through a shared-memory mailbox.

`FastDynSlave` is a pure clock adapter: it grants virtual time and reports
where the guest got to. This subclass adds the data path, so the guest's
firmware can drive and read a model that lives in tempo.

The exchange happens while the guest is stopped — after `advance_to` returns
and before the next slice is granted — so no locking is involved. See
`mailbox.py`.
"""

from __future__ import annotations

from pathlib import Path

from fastdyn_slave import FastDynSlave
from mailbox import Mailbox
from tempo import PortDir, PortType, StopReason
from tempo.participants import Port


class FastDynMailboxSlave(FastDynSlave):
    """A FastDyn slave with a `pin` output and a `sensor` input.

    Parameters
    ----------
    ram_file:
        The machine's `[Memory.main] memory_file`. Must be `backend = "file"`
        with `share = true`.
    mailbox_address:
        Guest address of the mailbox struct, matching the firmware.
    low, high:
        Volts the pin drives when the firmware writes 0 and 1. These mirror
        FastDyn's own `digital_out` pin parameters, so a run here is
        comparable with a run of its world plugin.
    """

    kind = "fastdyn-mailbox"

    def __init__(
        self,
        name: str,
        qmp_socket: str,
        ram_file: "str | Path",
        *,
        mailbox_address: int = 0x20040000,
        low: float = 0.0,
        high: float = 3.3,
        **kwargs,
    ) -> None:
        super().__init__(name, qmp_socket, **kwargs)
        # Added after the base class has declared its own ports, so the
        # clock-telemetry outputs keep their indices.
        #
        # `pin` is volts rather than the raw level, which is what a physical
        # model wants and what FastDyn's digital_out pin also produces.
        self.outputs["pin"] = Port("pin", PortType.FLOAT64, PortDir.OUTPUT, 0)
        self.inputs["sensor"] = Port("sensor", PortType.FLOAT64, PortDir.INPUT, 0)

        self.ram_file = Path(ram_file)
        self.mailbox_address = mailbox_address
        self.low = float(low)
        self.high = float(high)
        self._mailbox: Mailbox | None = None
        #: Set once the firmware has stamped its magic word.
        self.mailbox_live = False
        self.sensor_writes = 0

    # --- lifetime --------------------------------------------------------

    def on_initialize(self) -> None:
        super().on_initialize()
        if not self.ram_file.is_file():
            raise RuntimeError(
                f"{self.name}: no RAM image at {self.ram_file}. The machine "
                "needs [Memory.main] with backend = \"file\" and share = true."
            )
        self._mailbox = Mailbox(self.ram_file, address=self.mailbox_address)

    def on_destroy(self) -> None:
        if self._mailbox is not None:
            self._mailbox.close()
            self._mailbox = None
        super().on_destroy()

    # --- the data path ---------------------------------------------------

    def on_advance_to(self, target_ns: int) -> tuple[int, StopReason]:
        reached, reason = super().on_advance_to(target_ns)
        if self._mailbox is not None:
            if not self.mailbox_live and self._mailbox.live:
                # The guest starts paused, so the magic word only appears once
                # the firmware has actually run. Seeing it confirms both that
                # it booted and that the mailbox address matches its linker
                # script.
                self.mailbox_live = True
            level = self._mailbox.pin_level
            self.write_output("pin", self.high if level else self.low)
        return reached, reason

    def on_inputs_changed(self, slots: list[int]) -> None:
        """Publish a new sensor value into the guest's memory.

        Called at a communication point, with the guest stopped.
        """
        if self._mailbox is None:
            return
        volts = self.read_input("sensor")
        self._mailbox.millivolts = int(round(volts * 1000.0))
        self.sensor_writes += 1

    # --- reporting -------------------------------------------------------

    @property
    def firmware_samples(self) -> int:
        return 0 if self._mailbox is None else self._mailbox.samples

    def mailbox_report(self) -> str:
        if self._mailbox is None:
            return f"{self.name}: no mailbox"
        return (
            f"{self.name}: mailbox {'live' if self.mailbox_live else 'NOT stamped'}, "
            f"pin={self._mailbox.pin_level}, "
            f"last sensor write {self._mailbox.millivolts} mV, "
            f"{self.sensor_writes} writes, "
            f"{self._mailbox.samples} firmware samples"
        )
