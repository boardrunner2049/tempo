"""Managed distributed optimism; Python only configures and observes native work."""
from pathlib import Path
import copy
import os
import signal

import pytest
from tempo.config import from_dict
from tempo.errors import TempoError
from tempo._ffi import lib
import tomllib


def configuration():
    return tomllib.loads((Path(__file__).resolve().parents[1] /
                          "examples/runtime/distributed_optimistic.toml").read_text())


@pytest.mark.parametrize("hierarchy,reverse,trace", [(False, False, True), (True, True, True), (True, False, False)])
def test_distributed_matches_local_and_commits_after_all_acknowledgments(hierarchy, reverse, trace):
    raw = configuration()
    local = copy.deepcopy(raw)
    local["deployment"] = {"transport": "in_process"}
    with from_dict(local) as sim:
        sim.run()
        expected = sim.committed_events
        outputs = [sim.output(name) for name in ("A", "B", "C")]
    if not hierarchy:
        raw["deployment"] = {"transport": "tcp", "io_budget": 7}
    if reverse:
        raw["regions"][0]["order"] = ["C", "B", "A"]
        raw["coordination"]["reverse_delivery"] = True
    raw["trace"] = {"enabled": trace, "capacity": 8192}
    with from_dict(raw) as sim:
        sim.compile()
        children = list(sim._deployment.children.values())
        sim.run()
        assert sim.committed_events == expected
        assert [sim.output(name) for name in ("A", "B", "C")] == outputs
        assert sim.stats["rollbacks"] >= 2
        if trace:
            records = sim.trace.transport["records"]
            restores = [r for r in records if r["type"] == lib.TEMPO_WIRE_TW_RESTORE]
            assert len({r["destination"] for r in restores}) >= 2
            prepared = set()
            committed = set()
            decisions = 0
            for index, record in enumerate(records):
                kind = record["type"]
                if kind == lib.TEMPO_WIRE_TW_PREPARE:
                    if committed:
                        assert committed == {1, 2, 3}
                        committed.clear()
                        prepared.clear()
                    prepared.add(record["destination"])
                if kind == lib.TEMPO_WIRE_TW_COMMIT:
                    assert prepared == {1, 2, 3}
                    committed.add(record["destination"])
                    decisions += 1
                if kind in (lib.TEMPO_WIRE_TW_PREPARE, lib.TEMPO_WIRE_TW_COMMIT):
                    later = records[index+1:]
                    ack = next(r for r in later if r["type"] == lib.TEMPO_WIRE_TW_ACK)
                    assert ack["origin"] == record["destination"]
                    assert ack["request_id"] == record["request_id"]
            assert decisions >= 3 and committed == {1, 2, 3}
        assert all(p.poll() == 0 for p in children)
    assert all(p.poll() is not None for p in children)


def test_distributed_worker_loss_and_history_limit_reap_every_process():
    for failure in ("worker", "history"):
        raw = configuration()
        if failure == "history":
            raw["coordination"]["max_records"] = 2
        with from_dict(raw) as sim:
            sim.compile()
            children = list(sim._deployment.children.values())
            if failure == "worker":
                os.kill(sim._deployment.children[1].pid, signal.SIGKILL)
            with pytest.raises(TempoError):
                sim.run()
            assert not sim.committed_events
        assert all(p.poll() is not None for p in children)


def test_distributed_rejects_continuous_adapter_before_launch():
    from tempo.config import ConfigError
    raw = configuration()
    raw["participants"][-1]["type"] = "integrator"
    with pytest.raises(ConfigError, match="participant 'C'.*event-only"):
        from_dict(raw)
