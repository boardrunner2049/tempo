"""Verify that a managed guest is reclaimed after its controller uses os._exit.

Use the same rendered fleet configuration as verify.py. This test selects one
managed guest, without simulation wiring, to test process ownership only.
"""
import argparse
import json
from pathlib import Path
import subprocess
import sys
import tempfile
import time

parser = argparse.ArgumentParser(description=__doc__)
parser.add_argument('configuration', type=Path)
args = parser.parse_args()
child = r'''
import json, os, sys, tomllib
from pathlib import Path
from tempo.config import from_dict
source = Path(sys.argv[1]).resolve()
raw = tomllib.loads(source.read_text())
entry = next(p for p in raw['participants'] if p['type']=='fastdyn' and 'launch' in p)
entry['count'] = 1
raw['participants'] = [entry]
raw.pop('connections', None)
raw.pop('events', None)
raw['regions'] = [{'execution': 'event'}]
raw['coordination'] = {'mode': 'conservative'}
raw['deployment'] = {'transport': 'in_process'}
simulation = from_dict(raw, source=str(source)).compile()
guest = next(iter(simulation._external_instances.values())).keepalive[1]
records = [json.loads(line) for line in (guest.work/'fastdyn_timing.jsonl').read_text().splitlines()]
qemu = next(r['child_pid'] for r in records if r.get('phase')=='qemu.pid')
Path(sys.argv[2]).write_text(json.dumps(dict(work=str(guest.work), qemu=qemu)))
os._exit(0)
'''
with tempfile.TemporaryDirectory(prefix='tempo-owner-check-') as work:
    record = Path(work)/'guest.json'
    subprocess.run([sys.executable, '-c', child, str(args.configuration.resolve()), str(record)],
                   check=True, timeout=180)
    state = json.loads(record.read_text())
    deadline = time.monotonic()+20
    while Path(state['work']).exists() or Path(f"/proc/{state['qemu']}").exists():
        if time.monotonic() >= deadline: raise RuntimeError('unreclaimed guest: '+str(state))
        time.sleep(.05)
print('Controller exited without cleanup: QEMU reaped and private files removed')
