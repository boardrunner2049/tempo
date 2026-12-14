"""Optional real native FMI adapter configured through the public control plane."""
from pathlib import Path
import os

import pytest
from tempo.config import from_dict, ConfigError
from tempo.errors import TempoError


@pytest.fixture
def fmus(monkeypatch):
    build = Path(os.environ.get("TEMPO_LIB", Path(__file__).resolve().parents[1] / "build/libtempo.so")).resolve().parent
    library = build / "adapters/fmi/libtempo_fmi.so"
    directory = build / "tests/fmus"
    if not library.exists() or not directory.exists():
        pytest.skip("optional native FMI build/fixture unavailable")
    monkeypatch.setenv("TEMPO_FMI_LIB", str(library))
    return directory


def configured(directory, replay_safe=True):
    return {"runtime": {"end_time": "1s"}, "regions": [{"name": "FMU", "execution": "hybrid", "step": "1s"}],
            "participants": [{"name": "plant", "type": "fmi3", "directory": str(directory), "replay_safe": replay_safe}]}


@pytest.mark.parametrize("kind", ["normal", "short_false"])
def test_fmi_toml_profile_actual_time_and_event(fmus, kind):
    with from_dict(configured(fmus / kind)) as sim:
        assert "RESTORE_COMPLETE" in sim.compile().describe()
        sim.run()
        assert sim.now == 1000000000
        assert sim.output("plant", "x") == pytest.approx(.7)
        assert len(sim.committed_events) == 1
        assert sim.committed_events[0]["receive"][0] == 300000000
        assert sim.committed_events[0]["type"] == 1  # internal exact boundary is INT64
        assert sim.stats["checkpoints"] > 0
        with pytest.raises(TempoError, match="RESET"):
            sim.reset()


def test_fmi_profile_errors_before_execution(fmus):
    for kind, safe in [("no_state", True), ("normal", False)]:
        with from_dict(configured(fmus / kind, safe)) as sim, pytest.raises(TempoError, match="RESTORE_COMPLETE"):
            sim.compile()
    with from_dict(configured(fmus / "array")) as sim, pytest.raises(ConfigError, match="arrays"):
        sim.compile()
    with from_dict(configured(fmus / "overshoot")) as sim, pytest.raises(TempoError, match="outside grant"):
        sim.run()


def test_fmi_nested_boundary(fmus):
    child = configured(fmus / "normal")
    child["regions"][0]["step"] = "0.1s"
    raw = {"runtime": {"end_time": "1s"}, "regions": [{"execution": "hybrid", "step": "1s"}],
           "participants": [{"name": "nested", "type": "composite", "composition": child,
                             "outputs": {"out": "plant.x"}}]}
    with from_dict(raw) as sim:
        sim.run()
        assert sim.output("nested") == pytest.approx(.7)
        assert sim.committed_events[0]["receive"][0] == 300000000


def test_fmi_toml_example(fmus, tmp_path):
    from tempo.config import load_toml
    root = Path(__file__).resolve().parents[1]
    text = (root / "examples/runtime/fmi.toml").read_text()
    text = text.replace("../../build/tests/fmus/normal", str(fmus / "normal"))
    path = tmp_path / "fmi.toml"
    path.write_text(text)
    with load_toml(path) as sim:
        sim.run()
        assert sim.output("plant", "x") == pytest.approx(.7)


def test_nested_fmi_relative_path_uses_root_configuration(fmus, tmp_path):
    (tmp_path / "fixture").symlink_to(fmus / "normal", target_is_directory=True)
    child = configured("fixture")
    raw = {"runtime": {"end_time": "1s"}, "regions": [{"execution": "hybrid", "step": "1s"}],
           "participants": [{"name": "nested", "type": "composite", "composition": child,
                             "outputs": {"out": "plant.x"}}]}
    with from_dict(raw, source=str(tmp_path / "experiment.toml")) as sim:
        sim.run()
        assert sim.output("nested") == pytest.approx(.7)


def test_two_hundred_fmu_instances_from_one_declaration(fmus):
    raw = configured(fmus / 'normal')
    raw['regions'][0]['step'] = '0.1s'
    raw['participants'][0].update(name='plant{index}', count=200, checkpoint_budget=4096)
    raw['connections'] = [dict(count=200, **{'from': 'plant{index}.x', 'to': 'plant{index}.u'},
                               kind='sampled', sampling='constant', delay='0ns')]
    with from_dict(raw) as sim:
        sim.run()
        assert len(sim.ids) == 200
        assert sim.now == 1000000000
        # Seven explicit held-input steps after the exact 0.3 s mode boundary.
        assert all(sim.output('plant'+str(i), 'x') == pytest.approx(1.1**7-1) for i in range(200))
        assert len(sim.committed_events) == 200


def test_unconnected_fmu_ports_do_not_require_a_fictitious_producer_bound(fmus):
    raw = configured(fmus / 'normal', replay_safe=False)
    raw['regions'] = [{'execution': 'event'}]
    raw['coordination'] = {'mode': 'conservative', 'window': '1s'}
    with from_dict(raw) as sim:
        sim.run()
        assert sim.output('plant', 'x') == pytest.approx(.7)
        assert sim.now == 1000000000
        assert sim.committed_events[0]['receive'][0] == 300000000
