"""A mailbox in the guest's SRAM, shared with the host.

FastDyn can back a memory region with a file and map it `MAP_SHARED`
(`backend = "file"`, `share = true`). A process outside QEMU that maps the
same file then sees the guest's writes directly — which is how a tempo-owned
model exchanges values with firmware without going through a FastDyn plugin.

No locking is needed, and that is a property of slave mode rather than luck:
the guest only runs when the master has granted it virtual time, and the
master only touches the mailbox after the guest has stopped. The two never
execute at the same moment.
"""

from __future__ import annotations

import mmap
import struct
import time
from pathlib import Path

#: Matches `MAILBOX_MAGIC` in firmware/rlc_mailbox/main.c ("TMPO").
MAGIC = 0x4F504D54

#: Field offsets within the mailbox struct.
_MAGIC, _PIN, _MILLIVOLTS, _SAMPLES = 0, 4, 8, 12


class Mailbox:
    """The firmware's mailbox, mapped from the guest's RAM file.

    Parameters
    ----------
    path:
        The `memory_file` from the machine's `[Memory.main]`.
    address:
        Guest address of the mailbox struct.
    guest_base:
        Guest address the region starts at, so the file offset can be worked
        out.
    """

    def __init__(
        self,
        path: "str | Path",
        address: int = 0x20040000,
        guest_base: int = 0x20000000,
    ) -> None:
        self.path = Path(path)
        self.offset = address - guest_base
        if self.offset < 0:
            raise ValueError(
                f"mailbox address {address:#x} is below the region base "
                f"{guest_base:#x}"
            )
        self._file = self.path.open("r+b")
        try:
            self._map = mmap.mmap(self._file.fileno(), 0)
        except ValueError as exc:  # empty file: the guest has not started
            self._file.close()
            raise RuntimeError(
                f"{self.path} is empty; the guest has not created its RAM image yet"
            ) from exc
        if self.offset + 16 > len(self._map):
            self._map.close()
            self._file.close()
            raise ValueError(
                f"mailbox at offset {self.offset:#x} is past the end of "
                f"{self.path} ({len(self._map)} bytes)"
            )

    # --- lifetime --------------------------------------------------------

    def close(self) -> None:
        if getattr(self, "_map", None) is not None:
            self._map.close()
            self._map = None
        if getattr(self, "_file", None) is not None:
            self._file.close()
            self._file = None

    def __enter__(self) -> "Mailbox":
        return self

    def __exit__(self, *_exc) -> None:
        self.close()

    def __del__(self) -> None:  # pragma: no cover - best effort
        try:
            self.close()
        except Exception:
            pass

    # --- fields ----------------------------------------------------------

    def _read_u32(self, field: int) -> int:
        return struct.unpack_from("<I", self._map, self.offset + field)[0]

    def _read_i32(self, field: int) -> int:
        return struct.unpack_from("<i", self._map, self.offset + field)[0]

    def _write_i32(self, field: int, value: int) -> None:
        struct.pack_into("<i", self._map, self.offset + field, value)

    @property
    def live(self) -> bool:
        """True once the firmware has stamped its magic word.

        The guest starts paused, so this is false until the first slice has
        run. Checking it afterwards confirms both that the firmware booted and
        that the mailbox address agrees with the linker script.
        """
        return self._read_u32(_MAGIC) == MAGIC

    @property
    def pin_level(self) -> int:
        """The digital output the firmware is driving."""
        return self._read_u32(_PIN)

    @property
    def millivolts(self) -> int:
        """The analog input the firmware will read next."""
        return self._read_i32(_MILLIVOLTS)

    @millivolts.setter
    def millivolts(self, value: int) -> None:
        self._write_i32(_MILLIVOLTS, int(value))

    @property
    def samples(self) -> int:
        """How many samples the firmware has printed."""
        return self._read_u32(_SAMPLES)

    def wait_until_live(self, timeout: float = 5.0) -> bool:
        """Poll for the magic word. Only useful while the guest is running."""
        deadline = time.monotonic() + timeout
        while time.monotonic() < deadline:
            if self.live:
                return True
            time.sleep(0.05)
        return False

    def __repr__(self) -> str:
        if getattr(self, "_map", None) is None:
            return "<Mailbox (closed)>"
        if not self.live:
            return f"<Mailbox {self.path} not yet stamped>"
        return (
            f"<Mailbox pin={self.pin_level} millivolts={self.millivolts} "
            f"samples={self.samples}>"
        )
