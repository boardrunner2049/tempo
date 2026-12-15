"""Enumerations mirroring the C API.

These are IntEnums so they can be passed straight through to the library
while still printing readably in Python.
"""

from __future__ import annotations

from enum import IntEnum, IntFlag


class PortType(IntEnum):
    BOOL = 0
    INT64 = 1
    FLOAT32 = 2
    FLOAT64 = 3
    BYTES = 4

    @classmethod
    def parse(cls, value: "PortType | str | int") -> "PortType":
        if isinstance(value, PortType):
            return value
        if isinstance(value, int):
            return cls(value)
        aliases = {
            "bool": cls.BOOL,
            "int": cls.INT64,
            "int64": cls.INT64,
            "float32": cls.FLOAT32,
            "float": cls.FLOAT64,
            "float64": cls.FLOAT64,
            "double": cls.FLOAT64,
            "bytes": cls.BYTES,
        }
        try:
            return aliases[str(value).lower()]
        except KeyError:
            raise ValueError(
                f"unknown port type {value!r}; expected one of "
                + ", ".join(sorted(aliases))
            ) from None


class PortDir(IntEnum):
    INPUT = 0
    OUTPUT = 1


class StopReason(IntEnum):
    TARGET_REACHED = 0
    EVENT = 1
    BLOCKED = 2
    FINISHED = 3
    ERROR = 4


class Capability(IntFlag):
    """What a participant can do (S30).

    The scheduler branches on these rather than on which simulator is behind
    the participant.
    """

    RESET = 1 << 0
    SNAPSHOT = 1 << 1
    RESTORE = 1 << 2
    EARLY_RETURN = 1 << 3
    PREDICT_NEXT = 1 << 4
    SAME_TIME_ITER = 1 << 5
    AUTONOMOUS_BOUND = 1 << 6


class EventType(IntEnum):
    """Core event types. Adapter namespaces start at 0x0100 (S20)."""

    SIM_START = 0
    SIM_END = 1
    PARTICIPANT_RUN = 2
    PARTICIPANT_STOP = 3
    TIME_GRANT = 4
    SYNC_POINT = 5
    MICROSTEP = 6
    PORT_WRITE = 7
    PORT_READ = 8
    ROUTE_DELIVER = 9
    MESSAGE_SEND = 10
    MESSAGE_RECEIVE = 11
    MMIO_READ = 12
    MMIO_WRITE = 13
    INTERRUPT = 14
    WORLD_GET = 15
    WORLD_SET = 16
    RESET = 17
    USER_EVENT = 18
    INPUT_BATCH = 19
    BATCH_MEMBER = 20
    REACTION = 21

    @classmethod
    def parse(cls, value: "EventType | str | int") -> int:
        if isinstance(value, EventType):
            return int(value)
        if isinstance(value, int):
            return value
        name = str(value).upper().replace("-", "_")
        try:
            return int(cls[name])
        except KeyError:
            raise ValueError(
                f"unknown event type {value!r}; expected one of "
                + ", ".join(m.name.lower() for m in cls)
            ) from None


class EventNamespace(IntEnum):
    CORE = 0x0000
    FASTDYN = 0x0100
    FMI = 0x0200
    WORLD = 0x0300
    USER = 0x8000


class EventFlag(IntFlag):
    """Whether an event was merely recorded or actually stopped a participant.

    This is the distinction the whole observability design turns on (S11).
    """

    OBSERVE = 1 << 0
    SYNCHRONIZE = 1 << 1
    HAS_CAUSE = 1 << 2


#: A subscription that only records.
SUB_OBSERVE = 1 << 0
#: A subscription that stops the participant -- the slow path (S25).
SUB_BREAK = 1 << 1

ID_ANY = 0xFFFFFFFF
TIME_NEVER = 0xFFFFFFFFFFFFFFFF


class CommunicationKind(IntEnum):
    LEGACY = 0
    EVENT = 1
    SAMPLED = 2


class SamplingRule(IntEnum):
    NONE = 0
    CONSTANT = 1


class BoundaryPhase(IntEnum):
    PRE_EVENT = 0
    CLOSED = 1


class Progress(IntEnum):
    PROGRESSED = 0
    WAITING = 1
    COMPLETE = 2


class Feature(IntFlag):
    EVENT = 1 << 0
    REGISTERED_WORK = 1 << 1
    PRE_EVENT = 1 << 2
    VARIABLE_STEP = 1 << 3
    CONSTANT_INPUT = 1 << 4
    EARLY_RETURN = 1 << 5
    EVALUATE = 1 << 6
    RESTORE_COMPLETE = 1 << 7
    SERIALIZE_STATE = 1 << 8
    REPLAYABLE = 1 << 9
    STAGED_EFFECTS = 1 << 10
    RESET = 1 << 11
    OUTPUT_BOUND = 1 << 12
    KNOWN_ACTIVITY = 1 << 13
    PERIODIC = 1 << 14
    BOUNDARY_EVENTS = 1 << 15
    EVENT_DIRECTOR = 1 << 16
    MODEL_RESULTS = 1 << 17


class CoordinationResult(IntEnum):
    OK = 0
    DUPLICATE = 3
    STALE = 4


class Coupling(IntEnum):
    JACOBI = 0
    GAUSS_SEIDEL = 1


class StepControl(IntEnum):
    FIXED = 0
    DOUBLING = 1


class SamplePhase(IntEnum):
    BEFORE_INSTANT = 1


class WireMessageType(IntEnum):
    REGISTER = 1
    CAPABILITIES = 2
    INITIALIZE = 3
    READY = 4
    TIME_REQUEST = 5
    BOUND_UPDATE = 6
    TIME_GRANT = 7
    INPUT_BATCH = 8
    OUTPUT_BATCH = 9
    EVENT = 10
    REACHED = 11
    FAILURE = 12
    FINISHED = 13
    SHUTDOWN = 14
    TW_SAVE = 256
    TW_RESTORE = 257
    TW_RELEASE = 258
    TW_PREPARE = 259
    TW_COMMIT = 260
    TW_STATE = 261
    TW_ACK = 262
    TW_EVENT = 263


class BrokerPeerRole(IntEnum):
    PARENT = 1
    CHILD = 2
    WORKER = 3
    COORDINATOR = 4


class WorkerEffectKind(IntEnum):
    EMIT = 1
    TIMER = 2
    VALUE = 3


class ExecutionState(IntEnum):
    PROVISIONAL = 0
    UNDONE = 1
    COMMITTED = 2


class ModelResultKind(IntEnum):
    ASSERTION = 1
    FINISHED = 2


class ObservationKind(IntEnum):
    EVENT = 1
    REQUEST = 2
    GRANT = 3
    REACHED = 4
    CHECKPOINT = 5
    RESTORE = 6
    RELEASE = 7
    TRIAL = 8
    ACCEPT = 9
    REJECT = 10
    COMMIT = 11
    ROLLBACK = 12
    CANCEL = 13
    GVT = 14
    FAILURE = 15
    ERROR_ESTIMATE = 16
    PROVISIONAL_ACCEPT = 17
    ACTIVATION = 18
    BOUNDARY = 19
    MODEL_ASSERTION = 20
    MODEL_FINISHED = 21
    CHANNEL_BOUND = 22
    GRANT_CHANNEL = 23
    GRANT_INPUT = 24
    GRANT_ACTIVITY = 25
    GRANT_LIMIT = 26
    STOP = 27


class ProcessTraceDirection(IntEnum):
    RECEIVE = 1
    SEND = 2
