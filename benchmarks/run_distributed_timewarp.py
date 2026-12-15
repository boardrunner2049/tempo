#!/usr/bin/env python3
"""End-to-end local/TCP Time Warp comparison, including launch and cleanup."""
import argparse
import copy
import hashlib
import json
import platform
from pathlib import Path
import statistics
import subprocess
import time
import tomllib
from tempo.config import from_dict

root = Path(__file__).resolve().parents[1]
p = argparse.ArgumentParser(description=__doc__)
p.add_argument("--repetitions", type=int, default=3)
a = p.parse_args()
if a.repetitions < 1:
    p.error("repetitions must be positive")
source = root / "examples/runtime/distributed_optimistic.toml"
base = tomllib.loads(source.read_text())
result = {"revision": subprocess.check_output(["git", "rev-parse", "HEAD"], cwd=root, text=True).strip(),
          "worktree_modified": bool(subprocess.check_output(["git", "diff", "--name-only"], cwd=root)),
          "machine": platform.platform(), "python": platform.python_version(),
          "compiler": subprocess.check_output(["cc", "--version"], text=True).splitlines()[0],
          "input_sha256": hashlib.sha256(source.read_bytes()).hexdigest(),
          "measurement": "wall seconds including configuration, launch, run and cleanup",
          "cases": {}}
expected = None
for transport in ("in_process", "tcp"):
    raw = copy.deepcopy(base)
    if transport == "in_process":
        raw["deployment"] = {"transport": transport}
    rows = []
    for repetition in range(a.repetitions):
        started = time.perf_counter()
        with from_dict(raw) as sim:
            sim.run()
            records = sim.committed_events
            if expected is None:
                expected = records
            assert records == expected
            row = {"statistics": sim.stats, "outputs": [sim.output(n) for n in ("A", "B", "C")],
                   "committed_sha256": hashlib.sha256(json.dumps(records, sort_keys=True).encode()).hexdigest()}
        row["wall_seconds"] = time.perf_counter()-started
        rows.append(row)
    times = [r["wall_seconds"] for r in rows]
    result["cases"][transport] = {"median_seconds": statistics.median(times),
                                  "range_seconds": [min(times), max(times)], "runs": rows}
print(json.dumps(result, indent=2, sort_keys=True))
