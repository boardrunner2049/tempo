"""Optional native FMI library discovery; never an FMI execution loop."""
from pathlib import Path
import os

from ._ffi import ffi, _candidates
from .config import ConfigError


def native_library():
    explicit = os.environ.get("TEMPO_FMI_LIB")
    if explicit:
        candidates = [explicit]
    else:
        candidates = []
        roots = [Path(os.environ["TEMPO_LIB"]).parent] if "TEMPO_LIB" in os.environ else [p.parent for p in _candidates()]
        for root in dict.fromkeys(roots):
            candidates += [str(root / "libtempo_fmi.so"), str(root / "adapters/fmi/libtempo_fmi.so")]
        candidates.append("libtempo_fmi.so")
    errors = []
    for candidate in candidates:
        try:
            return ffi.dlopen(candidate)
        except OSError as exc:
            errors.append(str(exc))
    raise ConfigError("native FMI adapter is unavailable; build with -Dfmi=enabled or set TEMPO_FMI_LIB: " + errors[-1], "participants.fmi3")
