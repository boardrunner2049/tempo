"""Bounded declaration expansion, performed before native plan compilation."""
from copy import deepcopy
from .config import ConfigError


def expand(configuration):
    raw = deepcopy(configuration)
    for section in ("participants", "connections", "events"):
        entries = raw.get(section, [])
        result = []
        for position, original in enumerate(entries):
            location = f"{section}[{position}]"
            if not isinstance(original, dict):
                raise ConfigError("expected a table", location)
            entry = dict(original)
            repeated = "count" in entry
            count = entry.pop("count", 1)
            if isinstance(count, bool) or not isinstance(count, int) or not 1 <= count <= 10000:
                raise ConfigError("count must be an integer in 1..10000", location)
            if len(result) + count > 10000:
                raise ConfigError("expanded section exceeds 10000 entries", section)
            if section == "participants" and count > 1 and "{index}" not in entry.get("name", ""):
                raise ConfigError("repeated participant name must contain {index}", location)
            def substitute(value, index):
                if isinstance(value, str): return value.replace("{index}", str(index))
                if isinstance(value, list): return [substitute(v, index) for v in value]
                if isinstance(value, dict): return {k: substitute(v, index) for k, v in value.items()}
                return value
            for index in range(count):
                result.append(substitute(entry, index) if repeated else deepcopy(entry))
        if section in raw: raw[section] = result
    return raw
