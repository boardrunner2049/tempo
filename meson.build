project('tempo', 'c',
  version: '0.1.0',
  license: 'MIT',
  meson_version: '>=0.60.0',
  default_options: [
    'c_std=c11',
    'warning_level=3',
    'default_library=shared',
    'b_ndebug=if-release',
  ])

cc = meson.get_compiler('c')
math_dep = cc.find_library('m', required: true)

# Warnings we want, minus the ones that only produce noise for a C API whose
# vtable entries legitimately ignore arguments.
add_project_arguments(cc.get_supported_arguments([
  '-Wno-unused-parameter',
  '-Wstrict-prototypes',
  '-Wmissing-prototypes',
  '-Wshadow',
  '-Wpointer-arith',
  '-Wwrite-strings',
  '-Wvla',
]), language: 'c')

tempo_inc = include_directories('include', 'src', 'adapters/mock')

tempo_sources = files(
  'adapters/reference/reference.c',
  'src/base.c',
  'src/transport/wire.c',
  'src/transport/records.c',
  'src/transport/broker.c',
  'src/transport/request_ledger.c',
  'src/time.c',
  'src/util.c',
  'src/trace/trace.c',
  'src/routing/delivery.c',
  'src/federation/spec.c',
  'src/federation/compile.c',
  'src/federation/plan.c',
  'src/federation/graph.c',
  'src/scheduler/scheduler.c',
  'src/coordination/time.c',
  'src/coordination/channel.c',
  'src/coordination/runtime.c',
  'src/runtime/runtime.c',
  'src/runtime/results.c',
  'src/runtime/adapter_host.c',
  'src/transport/worker.c',
  'src/transport/worker_records.c',
  'src/transport/worker_session.c',
  'src/transport/process.c',
  'src/runtime/exchange.c',
  'src/state/state.c',
  'src/state/speculation.c',
  'src/composition/composite.c',
  'src/runtime/numerical.c',
  'src/runtime/periodic.c',
  'src/runtime/hybrid.c',
  'src/policies/periodic.c',
  'src/policies/numerical.c',
  'src/policies/event.c',
  'src/policies/timewarp.c',
  'src/policies/conservative.c',
  'adapters/mock/mock.c',
)

tempo_headers = files(
  'include/tempo/analysis.h',
  'include/tempo/fmi.h',
  'include/tempo/exchange.h',
  'include/tempo/coordination.h',
  'include/tempo/adapter.h',
  'include/tempo/reference.h',
  'include/tempo/policy.h',
  'include/tempo/runtime.h',
  'include/tempo/results.h',
  'include/tempo/state.h',
  'include/tempo/speculation.h',
  'include/tempo/timewarp.h',
  'include/tempo/numerical.h',
  'include/tempo/periodic.h',
  'include/tempo/hybrid.h',
  'include/tempo/composition.h',
  'include/tempo/base.h',
  'include/tempo/wire.h',
  'include/tempo/worker.h',
  'include/tempo/worker_wire.h',
  'include/tempo/worker_session.h',
  'include/tempo/process.h',
  'include/tempo/wire_records.h',
  'include/tempo/broker.h',
  'include/tempo/request_ledger.h',
  'include/tempo/event.h',
  'include/tempo/federation.h',
  'include/tempo/participant.h',
  'include/tempo/port.h',
  'include/tempo/scheduler.h',
  'include/tempo/tempo.h',
  'include/tempo/time.h',
  'include/tempo/trace.h',
)

# The shipped library exports exactly the TEMPO_API surface, which is also the
# surface the Python bindings dlopen.
libtempo = library('tempo',
  tempo_sources,
  dependencies: math_dep,
  include_directories: tempo_inc,
  c_args: cc.get_supported_arguments(['-fvisibility=hidden']),
  gnu_symbol_visibility: 'hidden',
  version: meson.project_version(),
  soversion: '0',
  install: true)

tempo_dep = declare_dependency(
  link_with: libtempo,
  include_directories: tempo_inc)

# Same code, all symbols visible, so C tests and benchmarks can reach the
# internals when a unit test genuinely needs to.
libtempo_internal = static_library('tempo_internal',
  tempo_sources,
  dependencies: math_dep,
  include_directories: tempo_inc,
  install: false)

tempo_internal_dep = declare_dependency(
  link_with: libtempo_internal,
  dependencies: math_dep,
  include_directories: tempo_inc)

install_headers(tempo_headers, subdir: 'tempo')
install_headers('adapters/mock/tempo_mock.h', subdir: 'tempo')

pkg = import('pkgconfig')
pkg.generate(libtempo,
  name: 'tempo',
  description: 'High-performance co-simulation scheduler',
  subdirs: '.')

subdir('tools/tempo-trace')
subdir('adapters/fmi')
subdir('tests')
subdir('benchmarks')
subdir('examples')

summary({
  'C compiler': cc.get_id() + ' ' + cc.version(),
  'C standard': get_option('c_std'),
  'build type': get_option('buildtype'),
  'library'   : get_option('default_library'),
}, section: 'tempo')
