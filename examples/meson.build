native_events = executable('native_events', 'native_events.c',
  include_directories: include_directories('../include'), link_with: libtempo)
test('native_events_example', native_events)

test('native_conservative_example', native_events, args: ['--conservative'])

native_numerical = executable('native_numerical', 'native_numerical.c',
  include_directories: include_directories('../include'), link_with: libtempo)
test('native_jacobi_example', native_numerical)
test('native_gauss_seidel_example', native_numerical, args: ['--gauss-seidel', '--reverse'])
test('native_iterative_jacobi_example', native_numerical, args: ['--iterate'])
test('native_iterative_gauss_seidel_example', native_numerical, args: ['--iterate', '--gauss-seidel'])

test('native_adaptive_example', native_numerical, args: ['--adaptive'])
test('native_adaptive_iterative_example', native_numerical, args: ['--adaptive', '--gauss-seidel', '--iterate'])

native_periodic = executable('native_periodic', 'native_periodic.c',
  include_directories: include_directories('../include'), link_with: libtempo)
test('native_periodic_example', native_periodic)

native_hybrid = executable('native_hybrid', 'native_hybrid.c',
  include_directories: include_directories('../include'), link_with: libtempo)
test('native_hybrid_example', native_hybrid)
test('native_adaptive_hybrid_example', native_hybrid, args: ['--adaptive'])
test('native_nested_hybrid_example', native_hybrid, args: ['--nested'])
test('native_nested_adaptive_hybrid_example', native_hybrid, args: ['--nested', '--adaptive'])

native_composition = executable('native_composition', 'native_composition.c',
  include_directories: include_directories('../include'), link_with: libtempo)
test('native_composition_jacobi_example', native_composition)
test('native_composition_gauss_seidel_example', native_composition, args: ['--gauss-seidel'])

test('native_mixed_hybrid_example', native_hybrid, args: ['--mixed'])
test('native_mixed_adaptive_hybrid_example', native_hybrid, args: ['--mixed', '--adaptive'])

test('native_nested_conservative_example', native_events, args: ['--nested', '--conservative'])

native_timewarp = executable('native_timewarp', 'native_timewarp.c',
  include_directories: include_directories('../include'), link_with: libtempo)
test('native_timewarp_example', native_timewarp)
test('native_timewarp_anti_first_example', native_timewarp, args: ['--anti-first', '--duplicates'])
test('native_timewarp_event_reference', native_timewarp, args: ['--reference'])
if fmi_xml.found() and not get_option('fmi').disabled()
  native_fmi = executable('native_fmi', 'native_fmi.c',
    include_directories: include_directories('../include'), link_with: [libtempo, libtempo_fmi], dependencies: math_dep)
endif
if get_option('fmi_reference') != ''
  if not fmi_xml.found() or get_option('fmi').disabled()
    error('fmi_reference requires the native FMI adapter')
  endif
  test('fmi_reference', native_fmi, args: [get_option('fmi_reference')], suite: 'integration', timeout: 60)
  test('fmi_reference_replay', native_fmi, args: [get_option('fmi_reference'), 'replay'], suite: 'integration', timeout: 60)
  test('fmi_reference_conservative', native_fmi, args: [get_option('fmi_reference'), 'conservative'], suite: 'integration', timeout: 60)
endif
