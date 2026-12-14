#!/usr/bin/env python3
"""Launch fresh real firmware runs; repeated budget execution stays in C."""
import argparse
import hashlib
import json
import os
from pathlib import Path
import re
import statistics
import subprocess
import sys
import tempfile
import time

p = argparse.ArgumentParser()
p.add_argument('--fastdyn', type=Path, required=True)
p.add_argument('--guest-config', type=Path, required=True, help='Fully rendered absolute-path guest TOML')
p.add_argument('--probe', type=Path, required=True)
p.add_argument('--output', type=Path, required=True)
p.add_argument('--tempo-library', type=Path, default=Path(os.environ['TEMPO_LIB']) if os.environ.get('TEMPO_LIB') else None)
p.add_argument('--repetitions', type=int, default=5)
a = p.parse_args()
if a.repetitions < 3: p.error('at least three repetitions')
if not a.tempo_library or not a.tempo_library.is_file(): p.error('--tempo-library or TEMPO_LIB must select the native library')
library = a.tempo_library.resolve()
run_env = dict(os.environ)
run_env['LD_LIBRARY_PATH'] = str(library.parent) + os.pathsep + run_env.get('LD_LIBRARY_PATH', '')
a.output.mkdir(parents=True, exist_ok=False)
configuration = a.guest_config.read_text()
(a.output / 'guest-template.toml').write_text(configuration)
metadata = {'fastdyn_revision': subprocess.check_output(['git', '-C', str(a.fastdyn), 'rev-parse', 'HEAD'], text=True).strip(),
            'probe_sha256': hashlib.sha256(a.probe.read_bytes()).hexdigest(), 'repetitions': a.repetitions,
            'timing': 'native monotonic time after initialization; separate launch-to-cleanup time; one warmup per mode',
            'python': sys.version, 'tempo_library': str(library),
            'tempo_library_sha256': hashlib.sha256(library.read_bytes()).hexdigest(),
            'script_sha256': hashlib.sha256(Path(__file__).read_bytes()).hexdigest(),
            'adapter_sha256': hashlib.sha256((a.probe.parent/'libfastdyn_tempo.so').read_bytes()).hexdigest()}
for key in ('qemu_path', 'binary', 'plugin_library'):
    path = Path(re.search(r'^'+key+r' = "([^"]+)"', configuration, re.M)[1])
    metadata[key] = {'path': str(path), 'sha256': hashlib.sha256(path.read_bytes()).hexdigest()}
(a.output / 'metadata.json').write_text(json.dumps(metadata, indent=2)+'\n')
rows = []
with tempfile.TemporaryDirectory(prefix='tempo-perf-') as temporary:
    base = Path(temporary)
    for repetition in range(-1, a.repetitions):
        for mode in ('budget', 'runtime'):
            name = f'{mode}-{repetition}'
            config = re.sub(r'^qmp_socket = .*$', f'qmp_socket = "{base/name}.qmp"', configuration, flags=re.M)
            config = re.sub(r'^memory_file = .*$', f'memory_file = "{base/name}.ram"', config, flags=re.M)
            path = base / (name+'.toml'); path.write_text(config)
            start = time.perf_counter()
            result = subprocess.run([sys.executable, str(a.fastdyn/'adapters/tempo/smoke.py'), '--config', str(path),
                '--probe', str(a.probe.resolve()), '--mode', mode, '--work-dir', str(base/name)],
                text=True, capture_output=True, timeout=60, env=run_env)
            elapsed = time.perf_counter()-start
            (a.output / (name+'.txt')).write_text(result.stdout+result.stderr)
            if result.returncode: raise RuntimeError(result.stdout+result.stderr)
            reached = [int(x) for x in re.findall(r'reached_ns=(\d+)', result.stdout)]
            if reached != list(range(500000,6000001,500000)): raise RuntimeError('wrong observed deadlines')
            counters = {key: int(value) for key, value in re.findall(r'(qmp_\w+)=(\d+)', result.stdout)}
            required = {'qmp_requests', 'qmp_frames_received', 'qmp_bytes_sent', 'qmp_bytes_received'}
            if not required <= counters.keys(): raise RuntimeError('native probe lacks coordination counters')
            row = {'mode': mode, 'repetition': repetition, 'warmup': repetition<0, 'launch_run_cleanup_seconds': elapsed,
                   'run_wall_seconds': float(re.search(r'run_wall_seconds=([\d.]+)', result.stdout)[1]),
                   'grants': 12, 'reached_ns': reached, 'coordination': counters,
                   'advances': 12 if mode == 'runtime' else 0, 'events_delivered': 0,
                   'checkpoints': 0, 'rollbacks': 0, 'cancellations': 0, 'peak_history_bytes': 0}
            rows.append(row)
            print(name, row['run_wall_seconds'], flush=True)
            (a.output/'raw.jsonl').write_text(''.join(json.dumps(r)+'\n' for r in rows))
summary = {}
for mode in ('budget','runtime'):
    times = [r['run_wall_seconds'] for r in rows if r['mode']==mode and not r['warmup']]
    summary[mode] = dict(median=statistics.median(times), minimum=min(times), maximum=max(times))
summary['runtime_to_budget_ratio'] = summary['runtime']['median']/summary['budget']['median']
(a.output/'summary.json').write_text(json.dumps(summary, indent=2)+'\n')
