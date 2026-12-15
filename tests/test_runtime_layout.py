"""Compare every V2 public struct field with the host C ABI, not guessed sizes."""
from pathlib import Path
import os
import subprocess
import sys

from tempo._ffi import ffi, lib

ROOT = Path(__file__).resolve().parents[1]
STRUCTS = [
    "tempo_reference_config_t",
    "tempo_fmi_config_t",
    "tempo_model_result_t",
    "tempo_timewarp_config_t", "tempo_timewarp_delay_t", "tempo_timewarp_stats_t",
    "tempo_speculation_config_t", "tempo_commit_protocol_t",
    "tempo_process_config_t", "tempo_process_observation_t",
    "tempo_worker_session_config_t",
    "tempo_worker_config_t", "tempo_worker_effect_t",
    "tempo_request_ledger_config_t",
    "tempo_broker_config_t", "tempo_broker_stats_t",
    "tempo_wire_message_t", "tempo_wire_peer_config_t",
    "tempo_connection_config_t", "tempo_payload_t", "tempo_semantic_key_t",
    "tempo_message_t", "tempo_sample_provenance_t", "tempo_bound_t",
    "tempo_time_request_t", "tempo_time_grant_t", "tempo_step_result_t",
    "tempo_progress_state_t", "tempo_capabilities_v2_t", "tempo_adapter_context_t",
    "tempo_adapter_t", "tempo_policy_requirements_t", "tempo_policy_t",
    "tempo_hybrid_config_t", "tempo_boundary_map_t", "tempo_composite_config_t",
    "tempo_numerical_config_t", "tempo_activation_t", "tempo_periodic_config_t",
    "tempo_bound_provider_t", "tempo_conservative_config_t",
    "tempo_runtime_config_t", "tempo_observation_t", "tempo_runtime_stats_t",
]


def test_v2_generated_declarations_are_current():
    subprocess.run([sys.executable, str(ROOT / "tools/generate_ffi_v2.py"), "--check"], check=True)


def test_v2_layout_matches_compiler(tmp_path):
    expected = []
    statements = []
    for name in STRUCTS:
        expected.append(ffi.sizeof(name))
        statements.append(f'printf("%zu\\n", sizeof({name}));')
        for field, _ in ffi.typeof(name).fields:
            expected.append(ffi.offsetof(name, field))
            statements.append(f'printf("%zu\\n", offsetof({name}, {field}));')
    source = tmp_path / "layout.c"
    source.write_text('#include <tempo/tempo.h>\n#include <stdio.h>\n'
                      'int main(void) {\n' + "\n".join(statements) + '\nreturn 0; }\n')
    exe = tmp_path / "layout"
    subprocess.run([os.environ.get("CC", "cc"), "-std=c11", "-I", str(ROOT / "include"),
                    str(source), "-o", str(exe)], check=True)
    actual = list(map(int, subprocess.check_output([str(exe)], text=True).split()))
    assert actual == expected


def test_v2_function_calls():
    from tempo.types import BoundaryPhase
    # Calls returning/accepting public tag and bound structs exercise libffi.
    tag = ffi.new("tempo_tag_t *", {"time": 42, "microstep": 3})
    result = ffi.new("tempo_tag_t *")
    assert lib.tempo_tag_after(tag[0], 0, result) == 0
    assert (result.time, result.microstep) == (42, 4)
    bound = ffi.new("tempo_bound_t *", {"tag": tag[0], "known": 1,
                                         "phase": int(BoundaryPhase.PRE_EVENT)})
    assert not lib.tempo_bound_closes(bound, tag[0])
    bound.phase = int(BoundaryPhase.CLOSED)
    assert lib.tempo_bound_closes(bound, tag[0])
    policy = lib.tempo_event_policy()
    assert policy.abi_version == 2
    assert policy.struct_size == ffi.sizeof("tempo_policy_t")
    assert ffi.string(policy.name) == b"event"


def test_wire_public_binding():
    from tempo.types import WireMessageType
    for kind in WireMessageType:
        assert getattr(lib, "TEMPO_WIRE_" + kind.name) == int(kind)
    payload = ffi.new("uint8_t[]", b"\x00\xffpayload")
    message = ffi.new("tempo_wire_message_t *", {
        "abi_version": 2, "struct_size": ffi.sizeof("tempo_wire_message_t"),
        "type": int(WireMessageType.EVENT), "epoch": 17, "sequence": 3,
        "source": 4, "destination": 5, "origin": 4,
        "payload": payload, "payload_size": 9,
    })
    frame = ffi.new("tempo_wire_frame_t **")
    assert lib.tempo_wire_encode(message, 9, frame) == 0
    try:
        size = ffi.new("size_t *")
        data = lib.tempo_wire_bytes(frame[0], size)
        assert bytes(ffi.buffer(data, size[0]))[:8] == b"TMP1\x00\x02\x00\x40"
        assert size[0] == 73
        assert bytes(ffi.buffer(lib.tempo_wire_message(frame[0]).payload, 9)) == b"\x00\xffpayload"
    finally:
        lib.tempo_wire_frame_free(frame[0])


def test_wire_typed_control_binding():
    envelope = ffi.new("tempo_wire_message_t *", {
        "abi_version": 2, "struct_size": ffi.sizeof("tempo_wire_message_t"),
        "type": lib.TEMPO_WIRE_TIME_REQUEST, "epoch": 17, "sequence": 3,
        "source": 4, "destination": 5, "origin": 4, "request_id": 42,
    })
    request = ffi.new("tempo_time_request_t *", {"request_id": 42,
                                                "desired": {"time": 10000000, "microstep": 7}})
    frame = ffi.new("tempo_wire_frame_t **")
    assert lib.tempo_wire_pack_request(envelope, request, 12, frame) == 0
    try:
        decoded = ffi.new("tempo_time_request_t *")
        assert lib.tempo_wire_unpack_request(frame[0], decoded) == 0
        assert (decoded.request_id, decoded.desired.time, decoded.desired.microstep) == (42, 10000000, 7)
    finally:
        lib.tempo_wire_frame_free(frame[0])


def test_broker_public_binding():
    from tempo.types import BrokerPeerRole
    for role in BrokerPeerRole:
        assert getattr(lib, "TEMPO_BROKER_" + role.name) == int(role)
    config = ffi.new("tempo_broker_config_t *", {
        "abi_version": 2, "struct_size": ffi.sizeof("tempo_broker_config_t"),
        "id": 10, "authority": 0, "epoch": 17, "max_peers": 2, "max_routes": 4,
    })
    broker = lib.tempo_broker_new(config)
    assert broker != ffi.NULL
    try:
        assert lib.tempo_broker_statistics(broker).forwarded == 0
        assert lib.tempo_broker_start(broker) < 0
        assert b"no parent/coordinator" in ffi.string(lib.tempo_broker_error(broker))
    finally:
        lib.tempo_broker_free(broker)


def test_worker_effect_enum():
    from tempo.types import WorkerEffectKind
    for kind in WorkerEffectKind:
        assert getattr(lib, "TEMPO_WORKER_" + kind.name) == int(kind)


def test_model_result_enums():
    from tempo.types import ModelResultKind, ObservationKind
    assert ModelResultKind.ASSERTION == lib.TEMPO_MODEL_ASSERTION
    assert ModelResultKind.FINISHED == lib.TEMPO_MODEL_FINISHED
    for kind in ObservationKind:
        assert kind == getattr(lib, "TEMPO_OBS_" + kind.name)


def test_process_trace_direction_enums():
    from tempo.types import ProcessTraceDirection
    for value in ProcessTraceDirection:
        assert value == getattr(lib, "TEMPO_PROCESS_"+value.name)
