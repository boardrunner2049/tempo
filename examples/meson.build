native_events = executable('native_events', 'native_events.c',
  include_directories: include_directories('../include'), link_with: libtempo)
test('native_events_example', native_events)

test('native_conservative_example', native_events, args: ['--conservative'])
