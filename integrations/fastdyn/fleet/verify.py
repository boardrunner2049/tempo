"""Optional live fleet acceptance, given a fully rendered single experiment file.

Run with the FastDyn/Tempo Python environment. This uses private setup handles
only to assert OS process/file reclamation; the simulation uses the public API.
"""
import argparse
import json
from pathlib import Path
import time
from tempo.config import load_toml

parser = argparse.ArgumentParser(description=__doc__)
parser.add_argument('configuration', type=Path)
parser.add_argument('--result', type=Path, required=True)
args = parser.parse_args()
started = time.monotonic()
with load_toml(args.configuration) as simulation:
    simulation.compile()
    guests = [(pid, instance.keepalive[1]) for pid, instance in simulation._external_instances.items()
              if isinstance(instance.keepalive, tuple) and instance.keepalive[1] is not None]
    qemu_pids = []
    for _, guest in guests:
        records = [json.loads(line) for line in (guest.work/'fastdyn_timing.jsonl').read_text().splitlines()]
        ids = [record['child_pid'] for record in records if record.get('phase') == 'qemu.pid']
        assert len(ids) == 1, records
        qemu_pids.extend(ids)
    simulation.run()
    assert simulation.finished
    assert all(guest.process.poll() is not None and not guest.work.exists() for _, guest in guests)
    assert all(not Path(f'/proc/{pid}').exists() for pid in qemu_pids), 'QEMU process was not reaped'
    reached = {}
    for record in simulation.trace.records:
        if record['kind_name'] == 'reached': reached[record['participant']] = record['tag'][0]
    assert all(reached.get(pid) == simulation.end for pid, _ in guests)
    result = dict(participants=len(simulation.ids), managed_guests=len(guests),
                  fmus=len(simulation._fmi), reached_ns=simulation.now,
                  statistics=simulation.stats, qemu_processes_reaped=True,
                  launcher_processes_reaped=True, private_files_removed=True,
                  elapsed_seconds=time.monotonic()-started)
args.result.write_text(json.dumps(result, indent=2)+'\n')
print(json.dumps(result, indent=2))
