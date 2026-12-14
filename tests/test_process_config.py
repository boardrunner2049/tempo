"""Python launches processes; all repeated protocol and simulation work is C."""
from pathlib import Path
import os
import signal

import pytest
from tempo.config import from_dict, ConfigError
from tempo.errors import TempoError


def event_run():
    return {"runtime": {"end_time": "8ms"}, "regions": [{"execution": "event"}],
            "coordination": {"mode": "conservative"},
            "participants": [{"name": "A", "type": "counter", "emit_events": True},
                             {"name": "B", "type": "counter"}],
            "connections": [{"from": "A.out", "to": "B.command", "kind": "event", "delay": "2ms"}],
            "events": [{"to": "A.command", "time": "1ms", "value": 1},
                       {"to": "A.command", "time": "1ms", "value": 0}]}


def deployment(hierarchy=False):
    config = {"transport": "tcp", "io_budget": 7}
    if hierarchy:
        config.update(brokers=[{"name": "root"}, {"name": "left", "parent": "root"},
                               {"name": "right", "parent": "root"}], workers={"A": "left", "B": "right"})
    return config


@pytest.mark.parametrize("hierarchy", [False, True])
def test_process_config_matches_local(hierarchy):
    raw = event_run()
    with from_dict(raw) as reference:
        reference.run()
        expected = reference.committed_events
    raw["deployment"] = deployment(hierarchy)
    with from_dict(raw) as sim:
        sim.compile()
        children = list(sim._deployment.children.values())
        assert len(children) == (5 if hierarchy else 3)
        assert "broker topology=" in sim.describe()
        sim.run()
        assert sim.finished and sim.output("B") == 2
        assert sim.committed_events == expected
        assert sim.stats["transport_forwarded"] > 0
        assert all(process.poll() == 0 for process in children)
        with pytest.raises(TempoError): sim.reset()
    assert all(process.poll() is not None for process in children)


def test_process_config_conservative_continuous_input():
    raw = event_run()
    raw["runtime"]["end_time"] = "1s"
    raw["participants"][1]["type"] = "integrator"
    raw["events"] = [{"to": "A.command", "time": "0.3s", "value": 1}]
    raw["connections"][0]["delay"] = 0
    raw["coordination"]["window"] = "0.5s"
    raw["deployment"] = deployment(True)
    with from_dict(raw) as sim:
        sim.run()
        assert sim.output("B") == pytest.approx(.7)
        assert sim.now == 1000000000
        assert sim.committed_events[-1]["receive"] == [300000000, 1]


def test_process_config_worker_failure_reaps_children():
    raw = event_run()
    raw["deployment"] = deployment(True)
    with from_dict(raw) as sim:
        sim.compile()
        children = list(sim._deployment.children.values())
        os.kill(sim._deployment.children[1].pid, signal.SIGKILL)
        with pytest.raises(TempoError, match="endpoint|worker|broker"):
            sim.run()
    assert all(process.poll() is not None for process in children)


def test_process_config_topology_validation():
    raw = event_run()
    raw["deployment"] = {"transport": "tcp", "brokers": [{"name": "a", "parent": "b"}, {"name": "b", "parent": "a"}]}
    with pytest.raises(ConfigError, match="root|cycle"):
        from_dict(raw)
    raw["deployment"] = deployment()
    raw["coordination"]["mode"] = "optimistic"
    with pytest.raises(ConfigError, match="distributed Time Warp"):
        from_dict(raw)


def test_process_toml_example_and_explain_cleanup():
    from tempo.config import load_toml
    path = Path(__file__).resolve().parents[1] / "examples/runtime/process.toml"
    with load_toml(path) as sim:
        sim.run()
        assert sim.output("x") == pytest.approx(.7)
    with load_toml(path) as sim:
        assert "transport=tcp" in sim.compile().describe()
        children = list(sim._deployment.children.values())
    assert all(process.poll() is not None for process in children)


def test_native_broker_idle_watchdog():
    import socket
    from tempo._ffi import ffi, lib
    from tempo.runtime import _v2
    left, right = socket.socketpair()
    broker = lib.tempo_broker_new(_v2("tempo_broker_config_t", id=5, authority=0, epoch=1, max_peers=1, max_routes=1))
    assert broker != ffi.NULL
    try:
        name = ffi.new("char[]", b"silent authority")
        config = _v2("tempo_wire_peer_config_t", fd=left.fileno(), name=name, max_payload=4096, max_queued_bytes=8192)
        index = ffi.new("uint32_t *")
        assert lib.tempo_broker_add_peer(broker, 0, 4, config, index) == 0
        left.detach()
        assert lib.tempo_broker_add_route(broker, 0, index[0]) == 0
        assert lib.tempo_broker_start(broker) == 0
        assert lib.tempo_broker_run(broker, 2, 17, 20) < 0
        assert b"broker 5" in ffi.string(lib.tempo_broker_error(broker))
        assert b"idle timeout" in ffi.string(lib.tempo_broker_error(broker))
    finally:
        lib.tempo_broker_free(broker)
        left.close()
        right.close()


@pytest.mark.parametrize("capacity", [2048, 2])
def test_process_trace_preserves_origin_coverage_and_grant_correlation(capacity, tmp_path):
    import json
    from tempo._ffi import lib
    raw = event_run()
    raw["runtime"]["end_time"] = "1s"
    raw["participants"][1]["type"] = "integrator"
    raw["events"] = [{"to": "A.command", "time": "0.3s", "value": 1}]
    raw["connections"][0]["delay"] = 0
    raw["coordination"]["window"] = "0.5s"
    with from_dict(raw) as local:
        local.run()
        expected = local.committed_events
    raw["deployment"] = deployment(True) | {"epoch": 7654321}
    raw["trace"] = {"enabled": True, "capacity": capacity}
    with from_dict(raw) as sim:
        sim.run()
        assert sim.output("B") == pytest.approx(.7)
        assert sim.committed_events == expected
        trace = sim.trace
        transport = trace.transport
        records = transport["records"]
        assert transport["workers"] == {"A": 1, "B": 2}
        assert records and all(r["epoch"] == 7654321 and r["abi_version"] == 2 for r in records)
        assert transport == sim.trace.transport  # observation does not pump or consume
        assert trace.dropped == sum(r["diagnostic_dropped"] for r in trace.regions)+transport["diagnostic_dropped"]
        if capacity == 2:
            assert len(records) == 2 and transport["diagnostic_dropped"] > 0
        else:
            assert transport["diagnostic_dropped"] == 0
            for origin in (1, 2):
                incoming = [r for r in records if r["direction"] == lib.TEMPO_PROCESS_RECEIVE and r["origin"] == origin]
                assert [r["sequence"] for r in incoming] == list(range(1, len(incoming)+1))
                assert all(r["covered_sequence"] == r["sequence"]-1 for r in incoming)
                assert all(r["source"] == origin and r["destination"] == 0 for r in incoming)
            grants = [r for r in records if r["type"] == lib.TEMPO_WIRE_TIME_GRANT]
            assert grants
            for grant in grants:
                assert grant["direction"] == lib.TEMPO_PROCESS_SEND
                assert any(o["kind"] == lib.TEMPO_OBS_GRANT and o["participant"] == grant["participant"]
                           and o["instance"] == grant["runtime_request_id"] for o in trace.records)
                reached = [r for r in records if r["type"] == lib.TEMPO_WIRE_REACHED
                           and r["origin"] == grant["destination"] and r["request_id"] == grant["request_id"]]
                assert len(reached) == 1
                assert reached[0]["runtime_request_id"] == grant["runtime_request_id"]
        trace.save(tmp_path/"process.json")
        assert json.loads((tmp_path/"process.json").read_text())["transport"] == transport
