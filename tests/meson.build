tempo_tests = [
  ['time',       'test_time.c'],
  ['trace',      'test_trace.c'],
  ['compile',    'test_compile.c'],
  ['graph',      'test_graph.c'],
  ['scheduler',  'test_scheduler.c'],
  ['causality',  'test_causality.c'],
  ['repair',     'test_repair.c'],
]

foreach t : tempo_tests
  exe = executable('test_' + t[0],
    files(t[1]),
    dependencies: tempo_internal_dep,
    install: false)
  test(t[0], exe, timeout: 60)
endforeach

# The Python control plane is tested with pytest, against the library that was
# just built.
#
# Use the interpreter Meson itself is running under rather than whatever
# `pytest` is first on PATH: in a virtual env those are usually different, and
# the wrong one fails with a missing cffi rather than a real result. If that
# interpreter cannot import what the tests need, say so and skip -- a C-only
# checkout should still build and test cleanly.
py = import('python').find_installation(required: false)
if py.found()
  probe = run_command(py, '-c', 'import cffi, pytest', check: false)
  if probe.returncode() == 0
    test('python', py,
      args: ['-m', 'pytest', '-q', meson.current_source_dir()],
      env: {
        'TEMPO_LIB': libtempo.full_path(),
        'PYTHONPATH': meson.project_source_root() / 'python',
      },
      depends: [libtempo],
      timeout: 120)
  else
    message('skipping Python tests: @0@ cannot import cffi and pytest'.format(
      py.full_path()))
  endif
else
  message('skipping Python tests: no Python installation found')
endif

# New policy/adapter tests deliberately link the public shared library.
runtime_test = executable('test_runtime', 'test_runtime.c',
  include_directories: include_directories('../include'), link_with: libtempo)
test('runtime', runtime_test, timeout: 60)
coordination_test = executable('test_coordination', 'test_coordination.c',
  include_directories: include_directories('../include'), link_with: libtempo)
test('coordination', coordination_test, timeout: 60)
numerical_test = executable('test_numerical', 'test_numerical.c',
  include_directories: include_directories('../include'), link_with: libtempo, dependencies: math_dep)
test('numerical', numerical_test, timeout: 60)
periodic_test = executable('test_periodic', 'test_periodic.c',
  include_directories: include_directories('../include'), link_with: libtempo)
test('periodic', periodic_test, timeout: 60)
hybrid_test = executable('test_hybrid', 'test_hybrid.c',
  include_directories: include_directories('../include'), link_with: libtempo)
test('hybrid', hybrid_test, timeout: 60)
limits_test = executable('test_limits', 'test_limits.c',
  include_directories: include_directories('../include'), link_with: libtempo)
test('limits', limits_test, timeout: 60)
scopes_test = executable('test_scopes', 'test_scopes.c',
  include_directories: include_directories('../include'), link_with: libtempo)
test('scopes', scopes_test, timeout: 60)
composition_test = executable('test_composition', 'test_composition.c',
  include_directories: include_directories('../include'), link_with: libtempo)
test('composition', composition_test, timeout: 60)
ingress_test = executable('test_ingress', 'test_ingress.c',
  include_directories: include_directories('../include'), link_with: libtempo)
test('ingress', ingress_test, timeout: 60)
event_composition_test = executable('test_event_composition', 'test_event_composition.c',
  include_directories: include_directories('../include'), link_with: libtempo)
test('event_composition', event_composition_test, timeout: 60)
wire_test = executable('test_wire', 'test_wire.c',
  include_directories: include_directories('../include'), link_with: libtempo)
test('wire', wire_test, timeout: 30)
wire_records_test = executable('test_wire_records', 'test_wire_records.c',
  include_directories: include_directories('../include'), link_with: libtempo)
test('wire_records', wire_records_test, timeout: 30)
broker_test = executable('test_broker', 'test_broker.c',
  include_directories: include_directories('../include'), link_with: libtempo)
test('broker', broker_test, timeout: 60)
request_ledger_test = executable('test_request_ledger', 'test_request_ledger.c',
  include_directories: include_directories('../include'), link_with: libtempo)
test('request_ledger', request_ledger_test, timeout: 30)
worker_test = executable('test_worker', 'test_worker.c',
  include_directories: include_directories('../include'), link_with: libtempo)
test('worker', worker_test, timeout: 30)
worker_wire_test = executable('test_worker_wire', 'test_worker_wire.c',
  include_directories: include_directories('../include'), link_with: libtempo)
test('worker_wire', worker_wire_test, timeout: 30)
worker_session_test = executable('test_worker_session', 'test_worker_session.c',
  include_directories: include_directories('../include'), link_with: libtempo)
test('worker_session', worker_session_test, timeout: 60)
process_test = executable('test_process', 'test_process.c',
  include_directories: include_directories('../include'), link_with: libtempo)
test('process', process_test, timeout: 120)
speculation_test = executable('test_speculation', 'test_speculation.c',
  include_directories: include_directories('../include'), link_with: libtempo)
test('speculation', speculation_test, timeout: 60)
timewarp_test = executable('test_timewarp', 'test_timewarp.c',
  include_directories: include_directories('../include'), link_with: libtempo)
test('timewarp', timewarp_test, timeout: 60)
results_test = executable('test_results', 'test_results.c',
  include_directories: include_directories('../include'), link_with: libtempo)
test('results', results_test, timeout: 60)
if py.found() and fmi_xml.found() and not get_option('fmi').disabled() and host_machine.cpu_family() == 'x86_64'
  fmi_fixture = shared_library('TempoIntegrator', 'fmi_fixture/fixture.c',
    include_directories: include_directories('../adapters/fmi/vendor'))
  fmi_package = custom_target('fmi_fixture_package', input: [fmi_fixture, 'fmi_fixture/modelDescription.xml'],
    output: 'fmi_fixture.stamp', command: [py, files('fmi_fixture/package.py'), '@INPUT0@', '@INPUT1@',
      meson.current_build_dir() / 'fmus', '@OUTPUT@'], build_by_default: true)
  fmi_test = executable('test_fmi', 'test_fmi.c', include_directories: include_directories('../include'),
    link_with: [libtempo, libtempo_fmi])
  test('fmi', fmi_test, args: [meson.current_build_dir() / 'fmus'], depends: fmi_package, timeout: 60)
endif

if py.found()
  test('external_policy_installed', py,
    args: [files('../examples/external_policy/check_installed.py'), meson.project_source_root(),
      meson.project_build_root(), find_program('meson').full_path(), cc.cmd_array()],
    timeout: 60, is_parallel: false)
endif
distributed_timewarp_test = executable('test_distributed_timewarp', 'test_distributed_timewarp.c',
  include_directories: include_directories('../include'), link_with: libtempo)
test('distributed_timewarp', distributed_timewarp_test, timeout: 120)
