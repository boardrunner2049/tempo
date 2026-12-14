"""Compare every V2 public struct field with the host C ABI, not guessed sizes."""
from pathlib import Path
import os
import subprocess
import sys

from tempo._ffi import ffi, lib

ROOT = Path(__file__).resolve().parents[1]
STRUCTS = [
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
