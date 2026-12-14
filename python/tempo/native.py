"""Public setup-only extension interface for native participant packages.

Factories and diagnostics execute only during setup/inspection/cleanup. Descriptor
callbacks must be compiled native functions, never ffi.callback/Python functions.
The exported ABI-mode ffi/lib let downstream packages declare their own native
factory functions while sharing Tempo's public C types. They are not a scheduler
callback API. See docs/runtime_configuration.md for ownership.
"""
from __future__ import annotations

from dataclasses import dataclass, field
import importlib
from typing import Callable
from types import MappingProxyType

from ._ffi import ffi, lib
from .config import ConfigError
from .types import PortType


@dataclass(frozen=True)
class NativePort:
    type: str = "float64"
    communication: str = "event"
    max_bytes: int = 0

    def __post_init__(self):
        kind = PortType.parse(self.type)
        if self.communication not in {"event", "sampled"} or self.max_bytes < 0:
            raise ValueError("native port requires event/sampled semantics and nonnegative capacity")
        if kind != PortType.BYTES and self.max_bytes:
            raise ValueError("only byte ports have a capacity")


@dataclass
class NativeInstance:
    """Owned until bind succeeds. Runtime then invokes native destroy exactly once.

    release is called only on pre-bind failure. error is optional post-failure
    inspection. keepalive retains loaded libraries/configuration through native
    destruction. shutdown releases setup-owned resources once after final
    completion/failure or close, including bound instances. Partial runs retain
    them. No lifecycle callback runs per event or communication step.
    """
    adapter: object
    state: object
    release: Callable[[], None]
    error: Callable[[], str] = lambda: ""
    keepalive: object = None
    shutdown: Callable[[], None] = lambda: None
    bound: bool = field(default=False, init=False)
    _stopped: bool = field(default=False, init=False)

    def stop(self):
        """Release setup-owned processes after the last native callback, once."""
        if not self._stopped:
            self._stopped = True
            self.shutdown()

    def close(self):
        if not self.bound:
            self.bound = True
            try:
                self.release()
            finally:
                self.stop()
        else:
            self.stop()


@dataclass(frozen=True)
class NativeParticipant:
    inputs: dict[str, NativePort]
    outputs: dict[str, NativePort]
    create: Callable[[], NativeInstance]

    def __post_init__(self):
        if not callable(self.create): raise ValueError("native create must be a setup callable")
        object.__setattr__(self, "inputs", MappingProxyType(dict(self.inputs)))
        object.__setattr__(self, "outputs", MappingProxyType(dict(self.outputs)))
        for mapping in (self.inputs, self.outputs):
            for name, port in mapping.items():
                if not isinstance(name, str) or not name or "." in name or not isinstance(port, NativePort):
                    raise ValueError("native ports require nonempty names without dots and NativePort declarations")


_FACTORIES = {}


def register_native_participant_type(name, factory):
    """Register factory(entry, source) -> NativeParticipant; validate all keys.

    Factory constructs a declaration only. Native creation is deferred to compile.
    The runtime owns successful bindings, including partial initialization failure.
    Registration cannot replace built-in or already registered types.
    """
    if not isinstance(name, str) or not name or not callable(factory):
        raise ValueError("native participant registration requires name and callable factory")
    if name in {"integrator", "counter", "algebraic", "composite", "fmi3"} or name in _FACTORIES:
        raise ValueError("native participant type already registered: "+name)
    _FACTORIES[name] = factory


def load_plugins(modules):
    if not isinstance(modules, list) or any(not isinstance(name, str) or not all(part.isidentifier() for part in name.split(".")) for name in modules):
        raise ConfigError("plugins must be a list of importable module names", "runtime.plugins")
    for module in modules:
        try: importlib.import_module(module)
        except ImportError as exc: raise ConfigError(f"plugin {module!r}: {exc}", "runtime.plugins") from None


def declaration(kind, entry, source):
    factory = _FACTORIES.get(kind)
    if factory is None: return None
    result = factory(entry, source)
    if not isinstance(result, NativeParticipant):
        raise ConfigError("native factory did not return NativeParticipant", source)
    return result
