"""Fleet declarations and setup-owned resources have deterministic lifetimes."""
import copy
import pytest
from tempo.config import ConfigError, from_dict
from tempo.native import NativeInstance, NativeParticipant, NativePort, ffi, lib, register_native_participant_type
from tempo.runtime import _v2


def configuration():
    return {'runtime': {'end_time': '1s'}, 'regions': [{'execution': 'hybrid', 'step': '1s'}],
            'participants': [{'name': 'x{index}', 'count': 200, 'type': 'integrator'}],
            'events': [{'to': 'x{index}.command', 'count': 200, 'time': '0.3s', 'value': 1}]}


def test_repeated_declarations_are_independent():
    raw = configuration()
    original = copy.deepcopy(raw)
    with from_dict(raw) as sim:
        sim.run()
        assert len(sim.ids) == 200
        assert all(sim.output(f'x{i}') == pytest.approx(.7) for i in range(200))
        assert len(sim.committed_events) == 200
    assert raw == original


@pytest.mark.parametrize('count', [0, -1, True, 10001, 1.5])
def test_expansion_limit(count):
    raw = configuration()
    raw['participants'][0]['count'] = count
    with pytest.raises(ConfigError, match='count'): from_dict(raw)


def test_repeated_names_require_index_and_validate_routes():
    raw = configuration()
    raw['participants'][0]['name'] = 'x'
    with pytest.raises(ConfigError, match='index'): from_dict(raw)
    raw = configuration()
    raw['connections'] = [{'count': 200, 'from': 'x{index}.out', 'to': 'x{index}.in',
                           'kind': 'sampled', 'sampling': 'constant', 'delay': '0ns'}]
    with from_dict(raw) as sim:
        sim.compile()
        assert len(sim.configuration['connections']) == 200
        assert sim.configuration['connections'][199]['to'] == 'x199.in'


@pytest.fixture(scope='module')
def owned():
    ledger = []
    def declaration(entry, source):
        def create():
            name = entry['name']
            if entry.get('interrupt'): raise KeyboardInterrupt()
            if entry.get('fail'): raise RuntimeError('startup failed '+name)
            ptr = ffi.new('tempo_reference_t **')
            assert lib.tempo_reference_new(_v2('tempo_reference_config_t', kind=1, gain=1), ptr) == 0
            ledger.append(('create', name))
            def shutdown():
                ledger.append(('stop', name))
                if entry.get('cleanup_fail'): raise RuntimeError('cleanup failed')
            return NativeInstance(lib.tempo_reference_adapter(ptr[0]), ptr[0],
                release=lambda: lib.tempo_reference_free(ptr[0]), shutdown=shutdown)
        return NativeParticipant({'in': NativePort(communication='sampled'), 'command': NativePort()},
                                 {'out': NativePort()}, create)
    register_native_participant_type('owned_fleet_fixture', declaration)
    return ledger


def test_owned_lifetime_partial_run_completion_and_close(owned):
    raw = configuration()
    raw['participants'] = [{'name': 'x0', 'type': 'owned_fleet_fixture'}]
    raw.pop('events')
    before = len(owned)
    with from_dict(raw) as sim:
        sim.run(until='0.5s')
        assert owned[before:] == [('create', 'x0')]
        sim.run(until='1s')
        assert owned[before:] == [('create', 'x0'), ('stop', 'x0')]
        assert sim.output('x0') == 0
    sim.close()
    assert owned[before:] == [('create', 'x0'), ('stop', 'x0')]


def test_owned_partial_setup_failure_cleans_previous_instances(owned):
    raw = configuration()
    raw.pop('events')
    raw['participants'] = [{'name': 'a', 'type': 'owned_fleet_fixture'},
                           {'name': 'b', 'type': 'owned_fleet_fixture', 'fail': True}]
    before = len(owned)
    with from_dict(raw) as sim, pytest.raises(RuntimeError, match='startup failed'):
        sim.compile()
    assert owned[before:] == [('create', 'a'), ('stop', 'a')]


def test_cleanup_failure_does_not_skip_other_instances(owned):
    raw = configuration()
    raw.pop('events')
    raw['participants'] = [{'name': 'a', 'type': 'owned_fleet_fixture', 'cleanup_fail': True},
                           {'name': 'b', 'type': 'owned_fleet_fixture'}]
    before = len(owned)
    sim = from_dict(raw).compile()
    with pytest.raises(RuntimeError, match='cleanup failed'): sim.close()
    sim.close()
    assert owned[before:] == [('create', 'a'), ('create', 'b'), ('stop', 'a'), ('stop', 'b')]


def test_keyboard_interrupt_during_setup_releases_owned_resources(owned):
    raw = configuration()
    raw.pop('events')
    raw['participants'] = [{'name': 'a', 'type': 'owned_fleet_fixture'},
                           {'name': 'b', 'type': 'owned_fleet_fixture', 'interrupt': True}]
    before = len(owned)
    sim = from_dict(raw)
    with pytest.raises(KeyboardInterrupt): sim.compile()
    assert owned[before:] == [('create', 'a'), ('stop', 'a')]
    sim.close()
