#!/usr/bin/env python3
"""Launch fresh real firmware runs; repeated budget execution stays in C."""
import argparse
import hashlib
import json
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
p.add_argument('--repetitions', type=int, default=5)
a = p.parse_args()
if a.repetitions < 3: p.error('at least three repetitions')
a.output.mkdir(parents=True, exist_ok=False)
configuration = a.guest_config.read_text()
(a.output / 'guest-template.toml').write_text(configuration)
metadata = {'fastdyn_revision': subprocess.check_output(['git', '-C', str(a.fastdyn), 'rev-parse', 'HEAD'], text=True).strip(),
            'probe_sha256': hashlib.sha256(a.probe.read_bytes()).hexdigest(), 'repetitions': a.repetitions,
            'timing': 'native monotonic time after initialization; separate launch-to-cleanup time; one warmup per mode',
            'python': sys.version}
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
                text=True, capture_output=True, timeout=60)
            elapsed = time.perf_counter()-start
            (a.output / (name+'.txt')).write_text(result.stdout+result.stderr)
            if result.returncode: raise RuntimeError(result.stdout+result.stderr)
            reached = [int(x) for x in re.findall(r'reached_ns=(\d+)', result.stdout)]
            if reached != list(range(500000,6000001,500000)): raise RuntimeError('wrong observed deadlines')
            row = {'mode': mode, 'repetition': repetition, 'warmup': repetition<0, 'launch_run_cleanup_seconds': elapsed,
                   'run_wall_seconds': float(re.search(r'run_wall_seconds=([\d.]+)', result.stdout)[1]),
                   'grants': 12, 'reached_ns': reached}
            rows.append(row)
            print(name, row['run_wall_seconds'], flush=True)
            (a.output/'raw.jsonl').write_text(''.join(json.dumps(r)+'\n' for r in rows))
summary = {}
for mode in ('budget','runtime'):
    times = [r['run_wall_seconds'] for r in rows if r['mode']==mode and not r['warmup']]
    summary[mode] = dict(median=statistics.median(times), minimum=min(times), maximum=max(times))
summary['runtime_to_budget_ratio'] = summary['runtime']['median']/summary['budget']['median']
(a.output/'summary.json').write_text(json.dumps(summary, indent=2)+'\n')
