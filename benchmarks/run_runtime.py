#!/usr/bin/env python3
"""Reproducible runtime/fidelity measurements; Python never steps a participant."""
from __future__ import annotations
import argparse
import copy
import hashlib
import json
import math
import os
from pathlib import Path
import platform
import statistics
import subprocess
import sys
import time
import tomllib
from datetime import datetime, timezone

ROOT = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(ROOT / "python"))
from tempo.config import from_dict


def digest(value):
    return hashlib.sha256(value).hexdigest()


def coupled(method, step, iterative=False):
    return {"runtime": {"end_time": "1s"},
        "regions": [{"execution": "time_stepped", "coupling": method,
                     "iteration": "fixed_point" if iterative else "none", "step": step,
                     "absolute_tolerance": 1e-11, "relative_tolerance": 0,
                     "order": ["A", "B"], "max_iterations": 100}],
        "participants": [{"name": "A", "type": "integrator", "initial": 1},
                         {"name": "B", "type": "integrator", "initial": 2}],
        "connections": [{"from": "A.out", "to": "B.in", "kind": "sampled", "sampling": "constant", "delay": 0},
                        {"from": "B.out", "to": "A.in", "kind": "sampled", "sampling": "constant", "delay": 0}]}


def events(count, mode="registered_events", trace=False):
    return {"runtime": {"end_time": count*1000+1000, "max_pending": count*4+32},
        "regions": [{"execution": "event"}], "coordination": {"mode": mode},
        "trace": {"enabled": trace, "capacity": count*16+32},
        "participants": [{"name": "A", "type": "counter", "emit_events": True}, {"name": "B", "type": "counter"}],
        "connections": [{"from": "A.out", "to": "B.command", "kind": "event", "delay": 0}],
        "events": [{"to": "A.command", "time": i*1000, "value": 1} for i in range(count)]}


def workloads(fmi):
    exact = {"A": math.cosh(1)+2*math.sinh(1), "B": math.sinh(1)+2*math.cosh(1)}
    for method in ("jacobi", "gauss_seidel"):
        for iterative in (False, True):
            for step in (100000000, 50000000, 25000000, 12500000):
                yield (f"{method}-{'iterative' if iterative else 'single'}-{step}ns", coupled(method, step, iterative), exact, "continuous endpoint error (not convergence residual)")
    for tolerance in (.001, .0001):
        config = coupled("jacobi", 500000000)
        config["regions"][0].update(step_control="step_doubling", error_absolute_tolerance=tolerance)
        yield (f"adaptive-jacobi-{tolerance}", config, exact, "step-doubling indicator and actual continuous error")
    for mode in ("registered_events", "conservative", "optimistic"):
        for trace in (False, True):
            config = events(1000, mode, trace)
            if mode == "optimistic":
                config["coordination"].update(forward_batch=2, delays=[{"destination": "A", "time": 0, "turns": 30}], duplicate_positive=True, duplicate_negative=True)
            yield (f"events-{mode}-trace-{int(trace)}", config, {"A": 1000, "B": 500500}, "exact occurrence count/sum and committed trace hash")
    config = tomllib.loads((ROOT / "examples/runtime/optimistic.toml").read_text())
    yield ("rollback-cascade", config, {"A": 11, "B": 21, "C": 31}, "real late-input rollback; committed result excludes canceled attempts")
    for nested in (False, True):
        config = events(100, "conservative")
        config["deployment"] = {"transport": "tcp"}
        if nested:
            config["deployment"].update(brokers=[{"name": "root"}, {"name": "left", "parent": "root"}, {"name": "right", "parent": "root"}], workers={"A": "left", "B": "right"})
        yield (f"process-{'hierarchy' if nested else 'root'}", config, {"A": 100, "B": 5050}, "same 100 events; wall run includes orderly shutdown/reaping")
    config = {"runtime": {"end_time": "1s"}, "regions": [{"execution": "periodic"}],
        "participants": [{"name": "A", "type": "counter", "period": "1ms"}, {"name": "B", "type": "counter", "period": "4ms"}],
        "connections": [{"from": "A.out", "to": "B.in", "kind": "sampled", "sampling": "constant", "delay": 0}]}
    yield ("multiple-rates", config, {"A": 1000, "B": 124750}, "before-instant constant holding at every B tick")
    config = {"runtime": {"end_time": "1s"}, "regions": [{"execution": "hybrid", "step": "10ms"}],
              "participants": [{"name": "x", "type": "integrator"}], "events": [{"to": "x.command", "time": "0.3s", "value": 1}]}
    yield ("hybrid-flat", config, {"x": .7}, "exact 0.3 s input boundary")
    child = copy.deepcopy(config)
    child.pop("events")
    config = {"runtime": {"end_time": "1s"}, "regions": [{"execution": "hybrid", "step": "100ms"}],
        "participants": [{"name": "plant", "type": "composite", "composition": child,
                          "inputs": {"command": {"child": "x.command", "kind": "event"}}, "outputs": {"out": "x.out"}}],
        "events": [{"to": "plant.command", "time": "0.3s", "value": 1}]}
    yield ("hybrid-nested", config, {"plant": .7}, "child 10 ms director under parent 100 ms grants")
    if fmi:
        for step in (100000000,):
            config = {"runtime": {"end_time": "1s"}, "regions": [{"execution": "time_stepped", "step": step}],
                "participants": [{"name": "FMU", "type": "fmi3", "directory": str(fmi.resolve()), "replay_safe": True}]}
            yield (f"reference-fmu-{step}ns", config, {"FMU.x": math.exp(-1)}, "Dahlquist continuous error; FMU Euler communication stepping")


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("--output", type=Path, required=True)
    parser.add_argument("--build", type=Path, default=ROOT / "build")
    parser.add_argument("--repetitions", type=int, default=5)
    parser.add_argument("--fmi-reference", type=Path)
    args = parser.parse_args()
    if args.repetitions < 3: parser.error("at least three measured repetitions required")
    args.output.mkdir(parents=True, exist_ok=False)
    (args.output / "configs").mkdir()
    build = args.build.resolve()
    library = Path(os.environ.get("TEMPO_LIB", build / "libtempo.so")).resolve()
    cpu = next((line.split(":",1)[1].strip() for line in Path("/proc/cpuinfo").read_text().splitlines() if line.startswith("model name")), "unknown")
    options = json.loads((build / "meson-info/intro-buildoptions.json").read_text())
    metadata = dict(revision=subprocess.check_output(["git", "rev-parse", "HEAD"], cwd=ROOT, text=True).strip(),
        utc=datetime.now(timezone.utc).isoformat(), python=sys.version, machine=platform.platform(), cpu=cpu,
        logical_cpus=os.cpu_count(), compiler=subprocess.check_output(["cc", "--version"], text=True).splitlines()[0],
        build_options={item["name"]: item["value"] for item in options if item["name"] in {"buildtype", "b_sanitize", "optimization", "debug", "default_library"}},
        library_sha256=digest(library.read_bytes()), script_sha256=digest(Path(__file__).read_bytes()),
        repetitions=args.repetitions, warmup_runs=1, timing="setup excludes run; run includes native simulation and process shutdown; cleanup excluded")
    if args.fmi_reference:
        metadata["fmi_inputs"]={str(path.relative_to(args.fmi_reference)): digest(path.read_bytes())
                                for path in args.fmi_reference.rglob("*") if path.is_file() and path.suffix in {".xml", ".so"}}
    (args.output / "metadata.json").write_text(json.dumps(metadata, indent=2)+"\n")
    summaries = []
    with (args.output / "runtime.jsonl").open("w") as raw:
        for name, configuration, expected, fidelity in workloads(args.fmi_reference):
            encoded = json.dumps(configuration, sort_keys=True, indent=2).encode()
            (args.output / "configs" / (name+".json")).write_bytes(encoded+b"\n")
            runs, trace_hash = [], None
            for repetition in range(-1, args.repetitions):
                setup = time.perf_counter()
                with from_dict(configuration) as sim:
                    sim.compile()
                    setup = time.perf_counter()-setup
                    started = time.perf_counter()
                    sim.run()
                    elapsed = time.perf_counter()-started
                    if not sim.finished: raise RuntimeError(name+": unfinished")
                    values = {key: sim.output(*key.split(".",1)) if "." in key else sim.output(key) for key in expected}
                    error = max(abs(values[key]-expected[key]) for key in expected)
                    if (name.startswith(("events", "process", "multiple", "hybrid", "rollback"))) and error > 1e-10:
                        raise RuntimeError(name+": fidelity mismatch "+str(values))
                    if name == "rollback-cascade" and not sim.stats["rollbacks"]:
                        raise RuntimeError("cascade did not exercise rollback")
                    records = sim.committed_events
                    hashed = digest(json.dumps(records, sort_keys=True).encode())
                    if trace_hash is not None and hashed != trace_hash: raise RuntimeError(name+": nondeterministic committed trace")
                    trace_hash = hashed
                    row = dict(workload=name, repetition=repetition, warmup=repetition<0,
                        setup_wall_seconds=setup, run_wall_seconds=elapsed, values=values, reference=expected,
                        max_endpoint_error=error, fidelity=fidelity, committed_trace_sha256=hashed,
                        committed_records=len(records), configuration_sha256=digest(encoded+b"\n"), statistics=sim.stats)
                raw.write(json.dumps(row, sort_keys=True)+"\n"); raw.flush()
                if repetition >= 0: runs.append(row)
            times = [row["run_wall_seconds"] for row in runs]
            summaries.append(dict(workload=name, median_seconds=statistics.median(times), min_seconds=min(times),
                max_seconds=max(times), error=runs[-1]["max_endpoint_error"], values=runs[-1]["values"],
                statistics=runs[-1]["statistics"], fidelity=fidelity))
            print(name, "median_s=", statistics.median(times), flush=True)
    (args.output / "summary.json").write_text(json.dumps(summaries, indent=2)+"\n")
    legacy = build / "benchmarks/bench_scheduler"
    for repetition in range(-1, args.repetitions):
        result = subprocess.run([str(legacy), "200", "1000"], text=True, capture_output=True, check=True)
        (args.output / f"legacy-{repetition}.txt").write_text(result.stdout + result.stderr)
        if result.stderr: raise RuntimeError("legacy benchmark: " + result.stderr)
    print("raw data:", args.output)


if __name__ == "__main__": main()
