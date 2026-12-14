#!/usr/bin/env python3
"""Build and run the native/Python acceptance suite, with optional real adapters."""
import argparse
import os
from pathlib import Path
import shutil
import subprocess
import sys
import tempfile

ROOT = Path(__file__).resolve().parents[1]
p = argparse.ArgumentParser(description=__doc__)
p.add_argument('--build', type=Path, default=ROOT/'build-acceptance')
p.add_argument('--without-fmi', action='store_true')
p.add_argument('--fmi-reference', type=Path)
p.add_argument('--fastdyn', type=Path)
p.add_argument('--fastdyn-python', type=Path, default=Path(sys.executable))
p.add_argument('--fastdyn-config', type=Path)
p.add_argument('--fastdyn-probe', type=Path)
a = p.parse_args()
if a.without_fmi and a.fmi_reference: p.error('--fmi-reference requires FMI')
if bool(a.fastdyn_config) != bool(a.fastdyn_probe): p.error('live FastDyn requires both --fastdyn-config and --fastdyn-probe')
if a.fastdyn_config and not a.fastdyn: p.error('live FastDyn requires --fastdyn source')
# Prevent Meson from silently skipping the Python acceptance aggregate.
import cffi, pytest  # noqa: F401
meson_local = Path(sys.executable).parent/'meson'
meson = str(meson_local) if meson_local.exists() else shutil.which('meson')
os.environ['PATH'] = str(Path(sys.executable).parent) + os.pathsep + os.environ.get('PATH', '')
def run(args, **kwargs):
    print('+', ' '.join(map(str,args)), flush=True)
    subprocess.run(list(map(str,args)), check=True, cwd=ROOT, **kwargs)
run(['git','rev-parse','HEAD'])
run([meson,'--version'])
print(sys.version, flush=True)
build = a.build.resolve()
setup = [meson,'setup',build,ROOT,'--buildtype=debugoptimized',
         '-Dfmi='+('disabled' if a.without_fmi else 'auto'),
         '-Dfmi_reference='+str(a.fmi_reference.resolve() if a.fmi_reference else '')]
if (build/'meson-private/coredata.dat').exists(): setup.append('--reconfigure')
run(setup)
import json
tests = json.loads(subprocess.check_output([meson, 'introspect', str(build), '--tests'], text=True))
if not any(t['name'] == 'python' for t in tests):
    raise RuntimeError('Meson selected a Python without cffi/pytest; use the development virtual environment')
run([meson,'compile','-C',build])
run([meson,'test','-C',build,'--print-errorlogs'])
adapter_env = dict(os.environ, TEMPO_LIB=str(build/'libtempo.so'),
                   LD_LIBRARY_PATH=str(build) + os.pathsep + os.environ.get('LD_LIBRARY_PATH', ''))
if a.fastdyn:
    # Installed Tempo SDK/json-c must be visible through PKG_CONFIG_PATH.
    run(['pkg-config', '--exists', 'tempo', 'json-c'])
    run([a.fastdyn_python, '-c', 'import pytest, tempo.native, fastdyn'])
    run([a.fastdyn_python,'-m','pytest','-q',a.fastdyn.resolve()/'tests/unit/test_tempo_native.py'],
        env=adapter_env)
if a.fastdyn_config:
    with tempfile.TemporaryDirectory(prefix='tempo-acceptance-') as temporary:
        run([a.fastdyn_python,a.fastdyn.resolve()/'adapters/tempo/smoke.py',
             '--config',a.fastdyn_config.resolve(),'--probe',a.fastdyn_probe.resolve(),
             '--work-dir',Path(temporary)/'live','--mode','runtime'], env=adapter_env)
print('Acceptance passed. Optional external jobs run only when explicitly supplied; see docs/acceptance.md.')
