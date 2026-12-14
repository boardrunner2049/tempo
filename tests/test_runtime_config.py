"""End-to-end native policy selection from the Python/TOML control plane."""
from pathlib import Path
import subprocess
import sys

import pytest
from tempo.config import from_dict, load_toml, ConfigError
from tempo.errors import TempoError


def numerical(coupling="jacobi", reverse=False, iteration="none"):
    return {"runtime": {"end_time": "0.5s"},
            "regions": [{"name": "plant", "execution": "time_stepped", "coupling": coupling,
                         "iteration": iteration, "step": "0.5s", "relative_tolerance": 0,
                         "absolute_tolerance": 1e-10, "order": ["B", "A"] if reverse else ["A", "B"]}],
            "participants": [{"name": "A", "type": "integrator", "initial": 1},
                             {"name": "B", "type": "integrator", "initial": 2}],
            "connections": [{"from": "A.out", "to": "B.in", "kind": "sampled", "sampling": "constant", "delay": 0},
                            {"from": "B.out", "to": "A.in", "kind": "sampled", "sampling": "constant", "delay": 0}]}


@pytest.mark.parametrize("coupling,reverse,iteration,expected", [
    ("jacobi", False, "none", (2, 2.5)), ("jacobi", True, "none", (2, 2.5)),
    ("gauss_seidel", False, "none", (2, 3)), ("gauss_seidel", True, "none", (2.25, 2.5)),
    ("jacobi", False, "fixed_point", (8/3, 10/3)),
    ("gauss_seidel", False, "fixed_point", (8/3, 10/3)),
])
def test_config_numerical(coupling, reverse, iteration, expected):
    with from_dict(numerical(coupling, reverse, iteration)) as sim:
        assert "physical delays explicit" in sim.compile().describe()
        sim.run()
        assert (sim.output("A"), sim.output("B")) == pytest.approx(expected, abs=1e-8)
        assert sim.finished and sim.now == 500000000
        sim.reset().run()
        assert (sim.output("A"), sim.output("B")) == pytest.approx(expected, abs=1e-8)


def test_config_algebraic():
    raw = numerical(iteration="fixed_point")
    raw["regions"][0]["algebraic"] = True
    raw["participants"] = [{"name": "A", "type": "algebraic", "gain": .5, "bias": 1},
                           {"name": "B", "type": "algebraic", "gain": .25}]
    with from_dict(raw) as sim:
        sim.run()
        assert (sim.output("A"), sim.output("B")) == pytest.approx((8/7, 2/7), abs=1e-8)
        assert sim.stats["advances"] == 0
        assert sim.now == 0


def test_config_hybrid():
    raw = {"runtime": {"end_time": "1s"}, "regions": [{"execution": "hybrid", "step": "1s"}],
           "participants": [{"name": "x", "type": "integrator"}],
           "events": [{"to": "x.command", "time": "0.3s", "value": 1}]}
    with from_dict(raw) as sim:
        sim.run()
        assert sim.output("x") == pytest.approx(.7)
        assert sim.stats["events"] == 1
        sim.reset().run()
        assert sim.output("x") == pytest.approx(.7)


def test_config_periodic():
    raw = {"runtime": {"end_time": "8ms"}, "regions": [{"execution": "periodic"}],
           "participants": [{"name": "A", "type": "counter", "period": "1ms"},
                            {"name": "B", "type": "counter", "period": "4ms"}]}
    with from_dict(raw) as sim:
        sim.run()
        assert (sim.output("A"), sim.output("B")) == (8, 2)
        assert sim.stats["activations"] == 10


@pytest.mark.parametrize("mode", ["conservative", "optimistic", "registered_events"])
def test_config_identical_events_and_end(mode):
    raw = {"runtime": {"end_time": "8ms"}, "regions": [{"execution": "event"}],
           "coordination": {"mode": mode}, "participants": [{"name": "A", "type": "counter"}],
           "events": [{"to": "A.command", "time": "1ms", "value": 1},
                      {"to": "A.command", "time": "1ms", "value": 1},
                      {"to": "A.command", "time": "8ms", "value": 10}]}
    with from_dict(raw) as sim:
        sim.run()
        assert sim.output("A") == 2
        sim.reset().run()
        assert sim.output("A") == 2


def test_config_rejections():
    raw = numerical()
    raw["connections"][0].pop("delay")
    with from_dict(raw) as sim, pytest.raises(ConfigError, match=r"connections\[0\]"):
        sim.compile()
    raw = numerical()
    raw["deployment"] = {"transport": "tcp"}
    with pytest.raises(ConfigError, match="deployment.transport"):
        from_dict(raw)
    raw = numerical()
    raw["participants"][0]["type"] = "counter"
    with from_dict(raw) as sim, pytest.raises(TempoError, match="participant 'A'"):
        sim.compile()
    raw = numerical()
    raw["regions"][0]["typo"] = True
    with pytest.raises(ConfigError, match="regions"):
        from_dict(raw)


def test_toml_dictionary_parity(tmp_path):
    path = tmp_path / "experiment.toml"
    path.write_text('''[runtime]
end_time = "8ms"
[[regions]]
name = "ticks"
execution = "periodic"
[[participants]]
name = "A"
type = "counter"
period = "1ms"
''')
    with load_toml(path) as sim:
        sim.run()
        assert sim.output("A") == 8


def test_trace_toggle_and_overflow(tmp_path):
    raw = {"runtime": {"end_time": "8ms"}, "regions": [{"execution": "event"}],
           "participants": [{"name": "A", "type": "counter"}],
           "events": [{"to": "A.command", "time": "1ms", "value": 1}]*3}
    with from_dict(raw) as plain:
        plain.run()
        expected = plain.committed_events
    raw["trace"] = {"enabled": True, "capacity": 1}
    with from_dict(raw) as traced:
        traced.run()
        assert traced.committed_events == expected
        assert traced.trace.dropped > 0
        traced.trace.save(tmp_path / "trace.json")
        traced.reset().run()
        assert traced.committed_events == expected


def test_step_doubling_uses_midpoint_inputs():
    raw = numerical()
    raw["regions"][0].update(step_control="step_doubling", error_absolute_tolerance=.13)
    with from_dict(raw) as sim:
        sim.run()
        assert (sim.output("A"), sim.output("B")) == (2.0625, 2.625)
        assert sim.stats["error_estimates"] == 1
    raw["regions"][0].update(error_absolute_tolerance=.1)
    with from_dict(raw) as sim:
        sim.run()
        assert sim.stats["error_rejections"] >= 1
        assert sim.finished


def test_config_optimistic_replay_matches_reference():
    raw = {"runtime": {"end_time": "20ms"}, "regions": [{"execution": "event"}],
           "participants": [{"name": name, "type": "counter", "emit_events": True}
                            for name in ["A", "B", "C"]],
           "connections": [{"from": "A.out", "to": "B.command", "kind": "event", "delay": "1ms"},
                           {"from": "B.out", "to": "C.command", "kind": "event", "delay": "1ms"}],
           "events": [{"to": "A.command", "time": "5ms", "value": 10},
                      {"to": "A.command", "time": "10ms", "value": 1}]}
    with from_dict(raw) as reference:
        reference.run()
        expected = reference.committed_events
        values = [reference.output(name) for name in ["A", "B", "C"]]
    raw["coordination"] = {"mode": "optimistic", "forward_batch": 1,
                           "duplicate_positive": True, "duplicate_negative": True,
                           "delays": [{"destination": "A", "time": "5ms", "turns": 15}]}
    with from_dict(raw) as optimistic:
        optimistic.run()
        assert optimistic.stats["rollbacks"] > 0
        assert optimistic.stats["timewarp_cancellations"] == optimistic.stats["cancellations"] > 0
        assert optimistic.stats["timewarp_peak_bytes"] > 0
        assert optimistic.committed_events == expected
        assert [optimistic.output(name) for name in ["A", "B", "C"]] == values


@pytest.mark.parametrize("example", ["numerical", "hybrid", "periodic", "events", "optimistic", "nested"])
def test_runnable_v2_examples(example):
    path = Path(__file__).resolve().parents[1] / "examples/runtime" / (example+".toml")
    with load_toml(path) as sim:
        assert "compatibility=none" in sim.compile().describe()
        sim.run()
        assert sim.finished


def test_v2_cli_trace_and_setup_error(tmp_path):
    root = Path(__file__).resolve().parents[1]
    trace = tmp_path / "trace.json"
    command = [sys.executable, "-m", "tempo.cli", str(root / "examples/runtime/hybrid.toml")]
    result = subprocess.run(command + ["--trace", str(trace), "--stats"], capture_output=True, text=True)
    assert result.returncode == 0, result.stderr
    assert "finished at 1s" in result.stdout
    assert '"schema": "tempo-runtime-v2"' in trace.read_text()
    bad = tmp_path / "bad.toml"
    bad.write_text((root / "examples/runtime/events.toml").read_text().replace('delay = "0ns"', 'sampling = "constant"'))
    result = subprocess.run([sys.executable, "-m", "tempo.cli", str(bad), "--explain"], capture_output=True, text=True)
    assert result.returncode == 1
    assert "connections[0]" in result.stderr
    assert "Traceback" not in result.stderr


def wrap(child, execution, *, step=None, inputs=None, outputs=None, conservative=False):
    region = {"name": "outer", "execution": execution}
    if step: region["step"] = step
    return {"runtime": dict(child["runtime"]), "regions": [region],
            "coordination": {"mode": "conservative" if conservative or execution!="event" else "registered_events"},
            "participants": [{"name": "group", "type": "composite", "composition": child,
                              "inputs": inputs or {}, "outputs": outputs or {}}]}


def test_config_nested_event_depth_and_reset():
    raw = {"runtime": {"end_time": "8ms"}, "regions": [{"execution": "event"}],
           "coordination": {"mode": "registered_events"},
           "participants": [{"name": "leaf", "type": "counter"}],
           "events": [{"to": "leaf.command", "time": "3ms", "value": 1}]*2}
    with from_dict(raw) as flat:
        flat.run()
        expected = flat.committed_events
    for level in range(10):
        raw = wrap(raw, "event", outputs={"out": ("leaf" if level==0 else "group")+".out"})
    raw["coordination"]["mode"] = "conservative"
    with from_dict(raw) as nested:
        assert "child director group" in nested.compile().describe()
        nested.run()
        assert nested.output("group") == 2
        assert nested.committed_events == expected
        nested.reset().run()
        assert nested.committed_events == expected


def test_config_nested_numerical_local_director():
    child = numerical()
    child["regions"][0]["step"] = "0.25s"
    raw = wrap(child, "time_stepped", step="0.5s", outputs={"A": "A.out", "B": "B.out"})
    raw["regions"][0]["coupling"] = "gauss_seidel"
    with from_dict(raw) as sim:
        sim.run()
        assert (sim.output("group", "A"), sim.output("group", "B")) == (2.0625, 2.625)
        sim.reset().run()
        assert sim.output("group", "B") == 2.625


def test_config_nested_hybrid_preserves_event_time():
    child = {"runtime": {"end_time": "1s"}, "regions": [{"execution": "hybrid", "step": "0.1s"}],
             "participants": [{"name": "x", "type": "integrator"}]}
    raw = wrap(child, "hybrid", step="1s", inputs={"command": {"child": "x.command", "kind": "event"}}, outputs={"out": "x.out"})
    raw["participants"].append({"name": "z", "type": "integrator"})
    raw["events"] = [{"to": "group.command", "time": "0.3s", "value": 1},
                     {"to": "z.command", "time": "0.4s", "value": 2}]
    with from_dict(raw) as sim:
        sim.run()
        assert sim.output("group") == pytest.approx(.7)
        assert sim.output("z") == pytest.approx(1.2)
        assert sim.committed_events[0]["receive"] == [300000000, 0]
        sim.reset().run()
        assert sim.output("group") == pytest.approx(.7)


def test_config_rejects_incompatible_composite():
    child = numerical()
    raw = wrap(child, "event", outputs={"out": "A.out"})
    with from_dict(raw) as sim, pytest.raises(TempoError):
        sim.compile()
    raw = wrap(child, "time_stepped", step="0.5s", inputs={"bad": {"child": "A.in", "kind": "event"}})
    with pytest.raises(ConfigError, match="boundary kind"):
        from_dict(raw)


def test_conservative_trace_explains_delivery_grant(tmp_path):
    import json
    from tempo.types import ObservationKind
    raw = {"runtime": {"end_time": "1s"}, "regions": [{"name": "federation", "execution": "event"}],
           "coordination": {"mode": "conservative", "window": "1s"},
           "participants": [{"name": "source", "type": "counter", "emit_events": True},
                            {"name": "plant", "type": "integrator"}],
           "connections": [{"from": "source.out", "to": "plant.command", "kind": "event", "delay": "0.2s"}],
           "events": [{"to": "source.command", "time": "0.3s", "value": 1}]}
    with from_dict(raw) as plain:
        plain.run()
        expected = plain.committed_events
        expected_output = plain.output("plant")
    raw["trace"] = {"enabled": True, "capacity": 512}
    with from_dict(raw) as sim:
        sim.run()
        assert sim.output("plant") == expected_output == .5
        assert sim.committed_events == expected
        trace = sim.trace
        inputs = [r for r in trace.records if r["kind"] == ObservationKind.GRANT_INPUT]
        assert inputs and all(r["participant_name"] == "plant" for r in inputs)
        assert any(r["tag"] == [500000000, 0] for r in inputs)
        grants = [r for r in trace.records if r["kind"] == ObservationKind.GRANT and r["tag"] == [500000000, 0]]
        assert grants
        assert any(r["instance"] == grants[0]["instance"] for r in inputs)
        bounds = [r for r in trace.records if r["kind"] == ObservationKind.CHANNEL_BOUND]
        assert any(r["instance"] == 1 and r["trial"] == 0 for r in bounds)
        assert all(r["policy"] == "conservative" and r["region"] == "federation" for r in trace.records)
        region, = trace.regions
        assert region["participants"] == ["source", "plant"]
        assert region["semantic_ids"] == [1, 0]
        assert region["routes"][0]["source"] == "source.out"
        assert region["routes"][0]["destination"] == "plant.command"
        assert region["routes"][0]["delay_ns"] == 200000000
        trace.save(tmp_path / "explained.json")
        assert json.loads((tmp_path / "explained.json").read_text())["regions"] == trace.regions
        sim.reset().run()
        assert sim.trace.regions[0]["epoch"] == 2
        assert sim.committed_events == expected


@pytest.mark.parametrize("child_capacity", [None, 2])
def test_nested_trace_preserves_director_context(child_capacity):
    child = numerical()
    child["regions"][0].update(name="plant", step="0.25s")
    if child_capacity is not None:
        child["trace"] = {"enabled": True, "capacity": child_capacity}
    raw = wrap(child, "time_stepped", step="0.5s", outputs={"A": "A.out", "B": "B.out"})
    raw["regions"][0]["coupling"] = "gauss_seidel"
    raw["trace"] = {"enabled": True, "capacity": 256}
    with from_dict(raw) as sim:
        sim.run()
        assert (sim.output("group", "A"), sim.output("group", "B")) == (2.0625, 2.625)
        trace = sim.trace
        scopes = {tuple(r["scope"]) for r in trace.records}
        assert scopes == {(), ("group",)}
        outer, inner = trace.regions
        assert outer["name"] == "outer" and inner["name"] == "plant"
        assert inner["participants"] == ["A", "B"]
        assert outer["settings"]["coupling"] == "gauss_seidel"
        assert inner["settings"].get("coupling", "jacobi") == "jacobi"
        assert inner["diagnostic_capacity"] == (256 if child_capacity is None else child_capacity)
        assert trace.dropped == sum(r["diagnostic_dropped"] for r in trace.regions)
        if child_capacity is not None:
            assert inner["diagnostic_dropped"] > 0
        assert all(r["participant_name"] in {"A", "B", None}
                   for r in trace.records if r["scope"] == ["group"])
        sim.reset().run()
        assert sim.output("group", "B") == 2.625


def test_cli_preserves_failed_trial_diagnostics(tmp_path):
    import json
    root = Path(__file__).resolve().parents[1]
    config, trace = tmp_path/"nonconvergent.toml", tmp_path/"failed.json"
    config.write_text((root/"examples/runtime/numerical.toml").read_text().replace("max_iterations = 100", "max_iterations = 1"))
    result = subprocess.run([sys.executable, "-m", "tempo.cli", str(config), "--trace", str(trace)],
                            capture_output=True, text=True)
    assert result.returncode == 1
    assert "nonconvergence" in result.stderr
    assert "finished at" not in result.stdout
    data = json.loads(trace.read_text())
    assert "nonconvergence" in data["failure"]
    assert data["committed_events"] == []
    assert any(r["kind_name"] == "reject" for r in data["diagnostics"])
    assert any(r["kind_name"] == "failure" for r in data["diagnostics"])
