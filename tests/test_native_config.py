"""Setup factories supply native descriptors; no Python execution callback."""
import pytest
from tempo.config import from_dict, ConfigError
from tempo.native import NativeParticipant, NativeInstance, NativePort, register_native_participant_type, ffi, lib
from tempo.runtime import _v2


@pytest.fixture(scope="module")
def factory():
    counts = {"create": 0, "unbound_release": 0}
    def declare(entry, location):
        if set(entry)-{"name", "type", "initial"}: raise ConfigError("unknown plugin key", location)
        def create():
            counts["create"] += 1
            pointer = ffi.new("tempo_reference_t **")
            config = _v2("tempo_reference_config_t", kind=1, gain=1, initial=entry.get("initial", 0))
            assert lib.tempo_reference_new(config, pointer) == 0
            def release():
                counts["unbound_release"] += 1
                lib.tempo_reference_free(pointer[0])
            return NativeInstance(lib.tempo_reference_adapter(pointer[0]), pointer[0], release)
        return NativeParticipant({"in": NativePort(communication="sampled"), "command": NativePort()}, {"out": NativePort(communication="sampled")}, create)
    register_native_participant_type("example_native_reference", declare)
    return counts


def test_native_factory_is_setup_only(factory):
    raw = {"runtime": {"end_time": "1s"}, "regions": [{"execution": "hybrid", "step": "1s"}],
           "participants": [{"name": "x", "type": "example_native_reference"}],
           "events": [{"to": "x.command", "time": "0.3s", "value": 1}]}
    before = factory["create"]
    with from_dict(raw) as sim:
        assert factory["create"] == before
        sim.run()
        assert sim.output("x") == pytest.approx(.7)
        sim.reset().run()
        assert sim.output("x") == pytest.approx(.7)
        assert factory["create"] == before+1
    assert factory["unbound_release"] == 0


def test_native_factory_validates_plugin_keys(factory):
    raw = {"runtime": {"end_time": "1s"}, "regions": [{"execution": "event"}],
           "participants": [{"name": "x", "type": "example_native_reference", "typo": 3}]}
    with pytest.raises(ConfigError, match="unknown plugin key"):
        from_dict(raw)
    raw["runtime"]["plugins"] = ["tempo_missing_adapter_package"]
    with pytest.raises(ConfigError, match="runtime.plugins"):
        from_dict(raw)


def test_typed_payload_configuration():
    from tempo.runtime import _configured_payload, _payload_value
    for kind, value in [(0, True), (1, 2**62), (2, .5), (3, .25), (4, "00ff01")]:
        payload, owner = _configured_payload(value, kind, "event")
        assert _payload_value(payload[0]) == value
    with pytest.raises(ConfigError, match="INT64"):
        _configured_payload(2**63, 1, "event")
    with pytest.raises(ConfigError, match="FLOAT32 overflow"):
        _configured_payload(1e40, 2, "event")


def test_native_factory_releases_unbound_instance():
    released = []
    def declare(entry, source):
        def create():
            pointer = ffi.new("tempo_reference_t **")
            assert lib.tempo_reference_new(_v2("tempo_reference_config_t", kind=1, gain=1), pointer) == 0
            invalid = ffi.new("tempo_adapter_t *")
            invalid[0] = lib.tempo_reference_adapter(pointer[0])[0]
            invalid.abi_version = 999
            def release():
                released.append(True)
                lib.tempo_reference_free(pointer[0])
            return NativeInstance(invalid, pointer[0], release, keepalive=invalid)
        return NativeParticipant({"in": NativePort(communication="sampled"), "command": NativePort()}, {"out": NativePort()}, create)
    register_native_participant_type("invalid_native_reference", declare)
    raw = {"runtime": {"end_time": "1s"}, "regions": [{"execution": "event"}],
           "participants": [{"name": "x", "type": "invalid_native_reference"}]}
    from tempo.errors import TempoError
    with from_dict(raw) as sim, pytest.raises(TempoError):
        sim.compile()
    assert released == [True]
