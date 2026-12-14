fmi_xml = dependency('libxml-2.0', required: get_option('fmi'))
if fmi_xml.found() and not get_option('fmi').disabled()
  fmi_dl = cc.find_library('dl')
  libtempo_fmi = library('tempo_fmi', 'fmi.c',
    include_directories: include_directories('../../include'),
    dependencies: [fmi_xml, fmi_dl, math_dep], link_with: libtempo,
    gnu_symbol_visibility: 'hidden', install: true)
  pkg.generate(libtempo_fmi, name: 'tempo-fmi', description: 'Tempo native FMI 3 scalar adapter', subdirs: '.')
endif
