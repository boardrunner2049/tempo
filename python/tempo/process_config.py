"""Process setup/cleanup only; worker, broker and authority loops are native."""
from __future__ import annotations

import copy
import json
import os
from pathlib import Path
import secrets
import signal
import socket
import subprocess
import sys
import tempfile

from ._ffi import ffi, lib
from .config import ConfigError, _reject_unknown
from .errors import TempoError, check
from .runtime import RuntimeSimulation, _v2


def validate_topology(config, participants):
    entries = config.get("brokers", [{"name": "root"}])
    if not entries or len(entries) > 256 or len(participants) > 4096:
        raise ConfigError("requires 1..256 brokers and at most 4096 workers", "deployment")
    brokers = {}
    for i, entry in enumerate(entries):
        _reject_unknown(entry, {"name", "parent"}, f"deployment.brokers[{i}]")
        name = entry.get("name")
        if not isinstance(name, str) or not name or name in brokers:
            raise ConfigError("broker name must be nonempty and unique", f"deployment.brokers[{i}]")
        brokers[name] = entry.get("parent")
    roots = [name for name, parent in brokers.items() if parent is None]
    if len(roots) != 1: raise ConfigError("broker tree requires exactly one root", "deployment.brokers")
    for name in brokers:
        path = set()
        current = name
        while current is not None:
            if current not in brokers or current in path or len(path) >= 64:
                raise ConfigError("unknown parent, cycle or depth beyond 64 at "+name, "deployment.brokers")
            path.add(current)
            current = brokers[current]
    assignments = config.get("workers", {})
    if set(assignments) - set(participants): raise ConfigError("worker assignment names unknown participant", "deployment.workers")
    workers = {name: assignments.get(name, roots[0]) for name in participants}
    if any(broker not in brokers for broker in workers.values()):
        raise ConfigError("worker assignment names unknown broker", "deployment.workers")
    for key in ("epoch", "timeout_ms", "io_budget", "work_budget", "max_payload", "max_effects", "max_receipts", "max_receipt_bytes", "max_queued_bytes"):
        if key in config and (isinstance(config[key], bool) or not isinstance(config[key], int) or config[key] <= 0 or config[key] >= (2**64 if key=="epoch" else 2**32)):
            raise ConfigError("setting must be a positive fixed-width integer", "deployment."+key)
    if config.get("timeout_ms", 10000) > 3600000:
        raise ConfigError("timeout exceeds one hour", "deployment.timeout_ms")
    return {"root": roots[0], "brokers": brokers, "workers": workers}


def _peer(fd, name, settings):
    encoded = ffi.new("char[]", name.encode())
    return _v2("tempo_wire_peer_config_t", fd=fd, name=encoded,
               max_payload=settings["max_payload"], max_queued_bytes=settings["max_queued_bytes"]), encoded


def _tcp_pair():
    with socket.socket(socket.AF_INET, socket.SOCK_STREAM) as listener:
        listener.bind(("127.0.0.1", 0))
        listener.listen(1)
        left = socket.socket(socket.AF_INET, socket.SOCK_STREAM)
        try:
            left.settimeout(10)
            left.connect(listener.getsockname())
            right, _ = listener.accept()
        except Exception:
            left.close()
            raise
    for stream in (left, right):
        stream.setblocking(True)
        stream.setsockopt(socket.IPPROTO_TCP, socket.TCP_NODELAY, 1)
    return left, right


class ProcessDeployment:
    def __init__(self, simulation):
        self.simulation = simulation
        config = simulation.configuration["deployment"]
        self.topology = validate_topology(config, simulation.ids)
        self.settings = dict(epoch=config.get("epoch", secrets.randbits(63)+1),
            timeout_ms=config.get("timeout_ms", 10000), io_budget=config.get("io_budget", 65536),
            work_budget=config.get("work_budget", 32), max_payload=config.get("max_payload", 4096),
            max_effects=config.get("max_effects", 64), max_receipts=config.get("max_receipts", 16384),
            max_receipt_bytes=config.get("max_receipt_bytes", 16*1024*1024),
            max_queued_bytes=config.get("max_queued_bytes", 32768))
        self.process = ffi.NULL
        self.children, self.logs, self.streams = {}, {}, []
        self.directory = None
        self.done = False
        self.statistics = {}
        self.broker_order = []

    def start(self):
        sim = self.simulation
        self.directory = tempfile.TemporaryDirectory(prefix="tempo-process-")
        path = Path(self.directory.name)
        names = list(sim.ids)
        nodes = {0: dict(kind="authority", name="authority", peers=[])}
        for name, pid in sim.ids.items():
            nodes[pid+1] = dict(kind="worker", name=name, participant=pid, peers=[])
        broker_ids = {name: len(names)+i+1 for i, name in enumerate(self.topology["brokers"])}
        for name, ident in broker_ids.items(): nodes[ident] = dict(kind="broker", name=name, peers=[])
        adjacency = {ident: [] for ident in nodes}
        def connect(a, b):
            left, right = _tcp_pair()
            self.streams.extend((left, right))
            for source, destination, stream in ((a,b,left), (b,a,right)):
                adjacency[source].append(destination)
                role = {"authority": 4, "worker": 3}.get(nodes[destination]["kind"])
                if role is None:
                    role = 1 if self.topology["brokers"].get(nodes[source]["name"]) == nodes[destination]["name"] else 2
                nodes[source]["peers"].append(dict(endpoint=destination, fd=stream.fileno(), role=role))
        root = broker_ids[self.topology["root"]]
        connect(0, root)
        for name, parent in self.topology["brokers"].items():
            if parent is not None: connect(broker_ids[parent], broker_ids[name])
        for name, broker in self.topology["workers"].items(): connect(broker_ids[broker], sim.ids[name]+1)
        for ident in broker_ids.values():
            routes = {}
            pending = [(neighbor, neighbor, ident) for neighbor in adjacency[ident]]
            while pending:
                destination, hop, previous = pending.pop()
                routes[str(destination)] = hop
                pending.extend((following, hop, destination) for following in adjacency[destination] if following != previous)
            nodes[ident]["routes"] = routes
        def depth(name):
            n = 0
            while self.topology["brokers"][name] is not None:
                name = self.topology["brokers"][name]
                n += 1
            return n
        self.broker_order = [broker_ids[name] for name in sorted(broker_ids, key=depth, reverse=True)]
        raw = copy.deepcopy(sim.configuration)
        raw["deployment"] = {"transport": "in_process"}
        manifest = path / "manifest.json"
        manifest.write_text(json.dumps(dict(configuration=raw, source=sim.source, settings=self.settings, nodes=nodes)))
        for ident, node in nodes.items():
            if ident == 0: continue
            log = (path / f"endpoint-{ident}.log").open("w+")
            self.logs[ident] = log
            self.children[ident] = subprocess.Popen([sys.executable, "-m", "tempo.process_config", str(manifest), str(ident)],
                pass_fds=[peer["fd"] for peer in node["peers"]], stdout=log, stderr=log, start_new_session=True)
        authority_fd = nodes[0]["peers"][0]["fd"]
        for stream in self.streams:
            if stream.fileno() == authority_fd: stream.detach()
            else: stream.close()
        self.streams.clear()
        peer = ffi.new("tempo_wire_peer_t **")
        config, encoded = _peer(authority_fd, "root broker "+self.topology["root"], self.settings)
        result = lib.tempo_wire_peer_new(config, peer)
        if result < 0:
            os.close(authority_fd)
            check(result, "root broker stream")
        config = _v2("tempo_process_config_t", authority=0, epoch=self.settings["epoch"],
            max_workers=len(names), max_payload=self.settings["max_payload"], max_effects=self.settings["max_effects"],
            receive_window=1024, max_receipts=self.settings["max_receipts"], io_budget=self.settings["io_budget"],
            timeout_ms=self.settings["timeout_ms"], max_receipt_bytes=self.settings["max_receipt_bytes"])
        self.process = lib.tempo_process_new(sim._runtime, peer[0], config)
        if not self.process:
            lib.tempo_wire_peer_free(peer[0])
            raise TempoError("cannot create authoritative process coordinator")
        if sim.policy == "time_warp":
            check(lib.tempo_process_enable_timewarp(self.process), "distributed Time Warp commitment protocol")
        for pid in sim.ids.values(): check(lib.tempo_process_add_worker(self.process, pid, pid+1), "worker mapping")
        result = lib.tempo_process_bind(self.process)
        if result < 0: raise TempoError(ffi.string(lib.tempo_process_error(self.process)).decode()+"; "+self.errors(), result)

    def trace(self):
        count, dropped = ffi.new("size_t *"), ffi.new("uint64_t *")
        records = lib.tempo_process_observations(self.process, count, dropped)
        fields = [name for name, _ in ffi.typeof("tempo_process_observation_t").fields if name != "_reserved"]
        return dict(authority=0, workers={name: pid+1 for name, pid in self.simulation.ids.items()},
                    topology=self.topology, diagnostic_dropped=int(dropped[0]),
                    records=[{name: int(getattr(record, name)) for name in fields} for record in records[0:count[0]]])

    def errors(self):
        return "; ".join(f"endpoint {ident}: {Path(log.name).read_text()[-2000:].strip()}"
                         for ident, log in self.logs.items() if Path(log.name).stat().st_size)

    def finish(self):
        if self.done: return
        brokers = ffi.new("uint32_t[]", self.broker_order)
        result = lib.tempo_process_close(self.process, brokers, len(self.broker_order))
        if result < 0: raise TempoError(ffi.string(lib.tempo_process_error(self.process)).decode()+"; "+self.errors(), result)
        for ident, process in self.children.items():
            try: status = process.wait(timeout=self.settings["timeout_ms"]/1000)
            except subprocess.TimeoutExpired: raise TempoError(f"endpoint {ident} failed to exit after SHUTDOWN") from None
            log = self.logs[ident]
            log.seek(0)
            text = log.read()
            if status: raise TempoError(f"endpoint {ident} exited {status}: {text[-2000:]}")
            if text.strip():
                summary = json.loads(text.splitlines()[-1])
                for key, value in summary.get("statistics", {}).items():
                    self.statistics["transport_"+key] = self.statistics.get("transport_"+key, 0)+value
        self.done = True

    def close(self):
        # Runtime/proxy destruction must precede this operation.
        lib.tempo_process_free(self.process)
        self.process = ffi.NULL
        for stream in self.streams: stream.close()
        self.streams.clear()
        for process in self.children.values():
            if process.poll() is None:
                try: os.killpg(process.pid, signal.SIGTERM)
                except ProcessLookupError: pass
        for process in self.children.values():
            try: process.wait(timeout=2)
            except subprocess.TimeoutExpired:
                try: os.killpg(process.pid, signal.SIGKILL)
                except ProcessLookupError: pass
                process.wait(timeout=2)
        for log in self.logs.values(): log.close()
        self.logs.clear()
        if self.directory: self.directory.cleanup()
        self.directory = None


def _endpoint(manifest, ident):
    settings = manifest["settings"]
    node = manifest["nodes"][str(ident)]
    if node["kind"] == "broker":
        config = _v2("tempo_broker_config_t", id=ident, authority=0, epoch=settings["epoch"],
                     max_peers=len(node["peers"]), max_routes=len(node["routes"]))
        broker = lib.tempo_broker_new(config)
        if not broker: raise TempoError("invalid broker configuration")
        try:
            indices = {}
            for peer in node["peers"]:
                config, encoded = _peer(peer["fd"], f"endpoint {peer['endpoint']}", settings)
                index = ffi.new("uint32_t *")
                check(lib.tempo_broker_add_peer(broker, peer["endpoint"], peer["role"], config, index), "broker peer")
                indices[peer["endpoint"]] = index[0]
            for destination, hop in node["routes"].items():
                check(lib.tempo_broker_add_route(broker, int(destination), indices[hop]), "broker route")
            check(lib.tempo_broker_start(broker), "broker start")
            result = lib.tempo_broker_run(broker, settings["work_budget"], settings["io_budget"], settings["timeout_ms"])
            if result != 2: raise TempoError(ffi.string(lib.tempo_broker_error(broker)).decode(), result)
            stats = lib.tempo_broker_statistics(broker)
            print(json.dumps(dict(statistics={name: int(getattr(stats, name)) for name, _ in ffi.typeof(stats).fields})))
        finally:
            lib.tempo_broker_free(broker)
        return
    sim = RuntimeSimulation(manifest["configuration"], manifest["source"])
    worker = peer = session = ffi.NULL
    model = ffi.new("tempo_reference_t **")
    try:
        sim.prepare_plan()
        pid = node["participant"]
        check(lib.tempo_reference_new(sim.models[pid], model), "worker reference model")
        config = _v2("tempo_worker_config_t", participant=pid, start=sim.start,
                     max_effects=settings["max_effects"], max_payload=settings["max_payload"],
                     max_effect_bytes=settings["max_payload"]*settings["max_effects"])
        worker = lib.tempo_worker_new(sim._plan, config, lib.tempo_reference_adapter(model[0]), model[0])
        if not worker: raise TempoError("worker rejected native participant contract")
        model[0] = ffi.NULL
        if sim.policy == "time_warp":
            coordination = sim.configuration.get("coordination", {})
            check(lib.tempo_worker_enable_speculation(worker, int(coordination.get("max_records", 4096)),
                int(coordination.get("max_bytes", 16*1024*1024))), "worker Time Warp restoration contract")
        config, encoded = _peer(node["peers"][0]["fd"], "authoritative coordinator", settings)
        pointer = ffi.new("tempo_wire_peer_t **")
        check(lib.tempo_wire_peer_new(config, pointer), "worker stream")
        peer = pointer[0]
        config = _v2("tempo_worker_session_config_t", worker=ident, authority=0, epoch=settings["epoch"],
            max_payload=settings["max_payload"], max_receipts=settings["max_receipts"], max_receipt_bytes=settings["max_receipt_bytes"])
        session = lib.tempo_worker_session_new(worker, peer, config)
        if not session: raise TempoError("cannot create worker session")
        worker = peer = ffi.NULL
        result = lib.tempo_worker_session_run(session, settings["work_budget"], settings["io_budget"], settings["timeout_ms"])
        if result != 2: raise TempoError(ffi.string(lib.tempo_worker_session_error(session)).decode(), result)
    finally:
        lib.tempo_worker_session_free(session)
        lib.tempo_worker_free(worker)
        lib.tempo_wire_peer_free(peer)
        lib.tempo_reference_free(model[0])
        sim.close()


def main():
    try:
        manifest = json.loads(Path(sys.argv[1]).read_text())
        _endpoint(manifest, int(sys.argv[2]))
    except Exception as exc:
        print(str(exc), file=sys.stderr)
        return 1
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
