"""Participants implemented in Python.

Python is normally kept out of the scheduler's loop, and for an in-process
participant that rule is absolute: a native adapter is the only sane answer
when `advance_to` costs tens of nanoseconds.

An **out-of-process** participant is a different shape. When every advance is
a blocking round trip to another process -- a QMP command to a QEMU instance,
a socket exchange with a network simulator -- the cost is the round trip, and
Python's contribution to it is unmeasurable. For that case, writing the
adapter in Python is the better engineering choice: it reuses the simulator's
own client library instead of reimplementing its protocol in C, and keeps
JSON parsing out of the runtime.

So this module exists for exactly one situation, and the docstring of
:class:`ExternalParticipant` says so. If you find yourself reaching for it for
something fast, write C instead: see ``docs/adapters.md``.
"""

from __future__ import annotations

import sys
import traceback

from ._ffi import ffi, lib
from .participants import Participant
from .types import Capability, PortType, StopReason, TIME_NEVER

_TEMPO_OK = 0
_TEMPO_ERR_PARTICIPANT = -12


def _fail(handle, exc) -> int:
    """Record a Python exception so it is not swallowed by the C boundary.

    A cffi callback that raises prints a traceback and returns a default
    value, which would look to the scheduler like success. Turning it into a
    negative status makes the run abort, and stashing the exception lets
    Simulation re-raise the real cause.
    """
    try:
        participant = ffi.from_handle(handle)
        participant.python_error = exc
    except BaseException:  # pragma: no cover - the handle itself is broken
        traceback.print_exception(type(exc), exc, exc.__traceback__, file=sys.stderr)
    return _TEMPO_ERR_PARTICIPANT


# One set of callbacks serves every instance: the `self` pointer is a cffi
# handle that maps back to the Python object. Defined at module scope so they
# stay alive for as long as the module does.

@ffi.callback("int(void *, const tempo_participant_context_t *)")
def _cb_initialize(handle, ctx):
    try:
        participant = ffi.from_handle(handle)
        participant._ctx = ctx
        participant.on_initialize()
        return _TEMPO_OK
    except BaseException as exc:
        return _fail(handle, exc)


@ffi.callback("int(void *, uint64_t, tempo_advance_result_t *)")
def _cb_advance_to(handle, target, out):
    try:
        participant = ffi.from_handle(handle)
        reached, reason = participant.on_advance_to(int(target))
        out.reached_time = int(reached)
        out.reason = int(reason)
        return _TEMPO_OK
    except BaseException as exc:
        return _fail(handle, exc)


@ffi.callback("void(void *)")
def _cb_destroy(handle):
    try:
        ffi.from_handle(handle).on_destroy()
    except BaseException as exc:  # pragma: no cover
        _fail(handle, exc)


@ffi.callback("int(void *)")
def _cb_reset(handle):
    try:
        ffi.from_handle(handle).on_reset()
        return _TEMPO_OK
    except BaseException as exc:
        return _fail(handle, exc)


@ffi.callback("uint64_t(void *)")
def _cb_next_event_time(handle):
    try:
        value = ffi.from_handle(handle).next_event_time()
        return TIME_NEVER if value is None else int(value)
    except BaseException as exc:
        _fail(handle, exc)
        return TIME_NEVER


@ffi.callback("int(void *, const uint32_t *, uint32_t)")
def _cb_inputs_changed(handle, slots, n):
    try:
        participant = ffi.from_handle(handle)
        participant.on_inputs_changed([int(slots[i]) for i in range(n)])
        return _TEMPO_OK
    except BaseException as exc:
        return _fail(handle, exc)


class ExternalParticipant(Participant):
    """A participant whose advance is a blocking call into another process.

    Subclass this and implement :meth:`on_advance_to`. Everything else is
    optional.

    **Only for out-of-process simulators.** Every advance crosses the Python/C
    boundary and then blocks on IPC, so the boundary cost is noise against the
    round trip. An in-process participant must be native instead — see
    ``docs/adapters.md``.

    Capabilities are declared, not inferred, and a declaration you cannot
    honour is worse than an absent one. In particular do not claim ``RESET``
    unless the far side can genuinely rewind.
    """

    kind = "external"

    def __init__(
        self,
        name: str,
        *,
        inputs=None,
        outputs=None,
        capabilities: "Capability | int" = 0,
        kind: str | None = None,
    ) -> None:
        super().__init__(name, inputs=inputs, outputs=outputs, kind=kind)
        self.capabilities = int(capabilities)
        #: Set when a callback raised, so the real cause survives the C boundary.
        self.python_error: BaseException | None = None
        self._ctx = None
        self._handle = None
        self._vtable = None
        self._caps = None

    # --- override these ---------------------------------------------------

    def on_initialize(self) -> None:
        """Called once, before the run. Slots are available from here on."""

    def on_advance_to(self, target_ns: int) -> tuple[int, StopReason]:
        """Execute without advancing beyond ``target_ns``.

        Return ``(reached_ns, reason)``. Reaching the target is not required;
        returning early is normal. Never return a time beyond the target, and
        never one before the participant's current time — the scheduler checks
        both and will abort the run.
        """
        raise NotImplementedError

    def on_reset(self) -> None:
        """Return to the initial state. Only called if ``RESET`` is declared."""

    def on_destroy(self) -> None:
        """Release whatever the participant holds."""

    def next_event_time(self) -> int | None:
        """Next externally relevant time, or ``None`` for "not known".

        Only consulted if ``PREDICT_NEXT`` is declared.
        """
        return None

    def on_inputs_changed(self, slots: list[int]) -> None:
        """New input values are visible. Called at communication points only."""

    # --- slot access ------------------------------------------------------

    def read_input(self, port: "str | int"):
        """Read an input slot by port name or local index."""
        index, port_type = self._resolve(port, self.inputs, "input")
        return _read(self._ctx.inputs[index], port_type)

    def write_output(self, port: "str | int", value) -> None:
        """Write an output slot by port name or local index.

        The scheduler notices the change when the participant next stops, and
        routes it then; writing the same value again costs nothing.
        """
        index, port_type = self._resolve(port, self.outputs, "output")
        _write(self._ctx.outputs[index], port_type, value)

    def _resolve(self, port, table, which):
        if self._ctx is None:
            raise RuntimeError(
                f"{self.name}: slots are not available until the run starts"
            )
        names = list(table)
        if isinstance(port, int):
            if not 0 <= port < len(names):
                raise IndexError(f"{self.name} has no {which} slot {port}")
            return port, table[names[port]].type
        if port not in table:
            available = ", ".join(names) or "none"
            raise KeyError(
                f"{self.name} has no {which} port {port!r}; its {which}s are: {available}"
            )
        return names.index(port), table[port].type

    # --- binding ----------------------------------------------------------

    def instantiate(self):
        # The handle is how a C callback finds this object again; it must
        # outlive the run, so it is stored on the instance.
        self._handle = ffi.new_handle(self)

        vtable = ffi.new("tempo_participant_vtable_t *")
        vtable.type_name = self._type_name_cdata()
        vtable.initialize = _cb_initialize
        vtable.advance_to = _cb_advance_to
        vtable.destroy = _cb_destroy
        vtable.reset = _cb_reset
        vtable.next_event_time = _cb_next_event_time
        vtable.snapshot = ffi.NULL
        vtable.restore = ffi.NULL
        vtable.inputs_changed = _cb_inputs_changed
        self._vtable = vtable

        caps = ffi.new("tempo_capabilities_t *")
        caps.flags = self.capabilities
        caps.preferred_step = 0
        caps.time_resolution = 1
        self._caps = caps

        return vtable, self._handle, caps

    def _type_name_cdata(self):
        # Keep the encoded bytes alive for as long as the vtable points at them.
        self._type_name_bytes = self.kind.encode()
        return ffi.new("char[]", self._type_name_bytes)

    def release(self) -> None:
        self._ctx = None
        self._handle = None
        self._vtable = None
        self._caps = None

    def raise_if_failed(self) -> None:
        """Re-raise a callback's exception, if one was recorded."""
        if self.python_error is not None:
            error = self.python_error
            self.python_error = None
            raise error


def _read(slot, port_type: PortType):
    if port_type is PortType.BOOL:
        return bool(slot.scalar.b)
    if port_type is PortType.INT64:
        return int(slot.scalar.i64)
    if port_type is PortType.FLOAT32:
        return float(slot.scalar.f32)
    if port_type is PortType.FLOAT64:
        return float(slot.scalar.f64)
    if slot.bytes == ffi.NULL or slot.len == 0:
        return b""
    return bytes(ffi.buffer(slot.bytes, slot.len))


def _write(slot, port_type: PortType, value) -> None:
    if port_type is PortType.BOOL:
        slot.scalar.b = bool(value)
    elif port_type is PortType.INT64:
        slot.scalar.i64 = int(value)
    elif port_type is PortType.FLOAT32:
        slot.scalar.f32 = float(value)
    elif port_type is PortType.FLOAT64:
        slot.scalar.f64 = float(value)
    else:
        payload = bytes(value)
        written = lib.tempo_slot_set_bytes(slot, payload, len(payload))
        if written < len(payload):
            raise ValueError(
                f"payload of {len(payload)} bytes does not fit the port's "
                f"{slot.capacity}-byte capacity"
            )
