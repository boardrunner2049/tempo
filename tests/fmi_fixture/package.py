"""Build-time packaging only. No Python in the FMI execution loop."""
import pathlib, shutil, sys
binary, xml, root, stamp = map(pathlib.Path, sys.argv[1:])
for name in ('normal', 'short_false', 'overshoot', 'no_state', 'array'):
    target = root / name
    dest = target / 'binaries' / 'x86_64-linux'
    dest.mkdir(parents=True, exist_ok=True)
    shutil.copyfile(binary, dest / 'TempoIntegrator.so')
    text = xml.read_text().replace('instantiationToken="normal"', f'instantiationToken="{name}"')
    if name == 'no_state': text = text.replace('canGetAndSetFMUState="true"', 'canGetAndSetFMUState="false"')
    if name == 'array': text = text.replace('start="0"/>', 'start="0"><Dimension start="2"/></Float64>', 1)
    (target / 'modelDescription.xml').write_text(text)
stamp.write_text('packaged\n')
