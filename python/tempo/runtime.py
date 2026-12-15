"""V2 configuration/control plane. All simulation work runs in native policies."""
from __future__ import annotations

import copy
import json
import math
from pathlib import Path

from ._ffi import ffi, lib, parse_duration
from .config import ConfigError, _reject_unknown
from .errors import CompileError, TempoError, check
from .types import Feature, PortType, ObservationKind


def _v2(typename, **fields):
    return ffi.new(typename + " *", dict(abi_version=2, struct_size=ffi.sizeof(typename), **fields))


def _time(value, location):
    try:
        result = parse_duration(value) if isinstance(value, str) else int(value)
        if isinstance(value, bool) or not isinstance(value, (int, str)):
            raise ValueError("time must be integer nanoseconds or a duration string")
        if result < 0 or result >= 2**64-1:
            raise ValueError("time is outside the finite nanosecond range")
        return result
    except (ValueError, TypeError, OverflowError) as exc:
        raise ConfigError(str(exc), location) from None


def _number(value, location):
    try:
        number = float(value)
        if not math.isfinite(number):
            raise ValueError("number must be finite")
        return number
    except (ValueError, TypeError) as exc:
        raise ConfigError(str(exc), location) from None


class RuntimeSimulation:
    """Native V2 run constructed with the same dictionary accepted by TOML.

    Configuration is copied. The context manager releases runtimes before plans;
    no CFFI/Python callbacks are installed. A failed native run is terminal until
    reset, and unsupported modes are errors rather than policy substitutions.
    """
    def __init__(self, configuration, source="<dict>", _depth=0, _configuration_source=None):
        if _depth >= 64: raise ConfigError("director depth exceeds 64", source)
        self._depth = _depth
        self._children = {}
        self._borrowed = False
        self._ports = []
        self._fmi = {}
        self._unbound_fmi = set()
        self._deployment = None
        self._external_declarations = {}
        self._external_instances = {}
        self._timewarp_statistics = ffi.NULL
        from .expansion import expand
        self.configuration = expand(configuration)
        self.source = source
        self._configuration_source = source if _configuration_source is None else _configuration_source
        self._spec = self._plan = self._runtime = ffi.NULL
        self._owned = []
        self._finished = False
        self._validate()

    def _validate(self):
        raw = self.configuration
        _reject_unknown(raw, {"runtime", "regions", "coordination", "deployment", "participants", "connections", "events", "trace"}, self.source)
        runtime = raw.get("runtime", {})
        _reject_unknown(runtime, {"end_time", "start_time", "time_unit", "work_budget", "max_microsteps", "max_payload", "max_pending", "plugins"}, "runtime")
        from .native import load_plugins
        load_plugins(runtime.get("plugins", []))
        if "end_time" not in runtime:
            raise ConfigError("end_time is required", "runtime")
        if runtime.get("time_unit", "ns") != "ns":
            raise ConfigError("only integer nanoseconds are implemented", "runtime.time_unit")
        self.end = _time(runtime["end_time"], "runtime.end_time")
        self.start = _time(runtime.get("start_time", 0), "runtime.start_time")
        if self.end <= self.start:
            raise ConfigError("end_time must follow start_time", "runtime")
        regions = raw.get("regions", [])
        if len(regions) != 1:
            raise ConfigError("this configuration profile requires one explicit root region; native composite API is separate", "regions")
        self.region = regions[0]
        _reject_unknown(self.region, {"name", "execution", "coupling", "iteration", "step_control", "step", "order", "max_iterations", "absolute_tolerance", "relative_tolerance", "algebraic", "min_step", "max_step", "max_retries", "error_absolute_tolerance", "error_relative_tolerance", "max_boundary_retries", "sample_phase"}, "regions[0]")
        execution = self.region.get("execution")
        if execution not in {"event", "time_stepped", "hybrid", "periodic"}:
            raise ConfigError("execution must be event, time_stepped, hybrid or periodic", "regions[0].execution")
        coord = raw.get("coordination", {})
        _reject_unknown(coord, {"mode", "lookahead_provider", "window", "stall_limit", "max_records", "max_frames", "max_bytes", "max_lead", "forward_batch", "reverse_delivery", "duplicate_positive", "duplicate_negative", "delays"}, "coordination")
        mode = coord.get("mode", "conservative")
        if mode not in {"conservative", "optimistic", "registered_events"}:
            raise ConfigError("mode must be conservative, optimistic or registered_events", "coordination.mode")
        if coord.get("lookahead_provider", "declared_bounds") != "declared_bounds":
            raise ConfigError("only declared_bounds is configured by this profile", "coordination.lookahead_provider")
        allowed_coord = {"mode", "lookahead_provider"}
        if mode == "optimistic":
            allowed_coord |= {"max_records", "max_frames", "max_bytes", "max_lead", "forward_batch", "reverse_delivery", "duplicate_positive", "duplicate_negative", "delays"}
        elif execution == "event" and mode == "conservative":
            allowed_coord |= {"window", "stall_limit"}
        extra = set(coord) - allowed_coord
        if extra:
            raise ConfigError("settings do not apply to selected execution/mode: " + ", ".join(sorted(extra)), "coordination")
        deployment = raw.get("deployment", {})
        _reject_unknown(deployment, {"transport", "brokers", "workers", "epoch", "timeout_ms", "io_budget", "work_budget", "max_payload", "max_effects", "max_receipts", "max_receipt_bytes", "max_queued_bytes"}, "deployment")
        if deployment.get("transport", "in_process") not in {"in_process", "tcp"}:
            raise ConfigError("transport must be in_process or tcp", "deployment.transport")
        if deployment.get("transport", "in_process") == "tcp" and execution != "event":
            raise ConfigError(f"{mode} {execution}: process profile requires event execution; numerical transport is unsupported", "deployment.transport")
        if deployment.get("transport", "in_process") == "in_process" and set(deployment)-{"transport"}:
            raise ConfigError("broker/worker settings require tcp transport", "deployment")
        if mode == "registered_events" and execution != "event":
            raise ConfigError("registered_events requires event execution", "coordination.mode")
        if mode == "optimistic" and execution != "event":
            raise ConfigError("optimistic execution requires registered event-only participants", "regions[0]")
        self.policy = "time_warp" if mode == "optimistic" else {"event": "conservative", "time_stepped": "numerical", "hybrid": "hybrid", "periodic": "periodic"}[execution]
        if mode == "registered_events": self.policy = "event"
        if execution not in {"time_stepped", "hybrid"}:
            forbidden = set(self.region) - {"name", "execution", "order", "sample_phase"}
            if forbidden:
                raise ConfigError("numerical settings require time_stepped or hybrid: " + ", ".join(sorted(forbidden)), "regions[0]")
        if "sample_phase" in self.region and execution != "periodic":
            raise ConfigError("sample_phase requires periodic execution", "regions[0].sample_phase")
        if "order" in self.region and execution in {"event", "periodic"} and mode != "optimistic":
            raise ConfigError("event/periodic semantic order is runtime-defined", "regions[0].order")
        if self.region.get("sample_phase", "before_instant") != "before_instant":
            raise ConfigError("only before_instant sampling is implemented", "regions[0].sample_phase")
        participants = raw.get("participants", [])
        if not participants:
            raise ConfigError("participants are required", "participants")
        self.ids = {}
        self.models = []
        for i, entry in enumerate(participants):
            location = f"participants[{i}]"

            name = entry.get("name")
            if not isinstance(name, str) or not name or "." in name or name in self.ids:
                raise ConfigError("name must be unique, nonempty and contain no dot", location)
            from .native import declaration
            external = declaration(entry.get("type"), copy.deepcopy(entry), self._configuration_source)
            if external is not None:
                self.ids[name] = i
                self.models.append(None)
                self._external_declarations[i] = external
                self._ports.append((list(external.inputs), list(external.outputs)))
                continue
            if entry.get("type") == "fmi3":
                _reject_unknown(entry, {"name", "type", "directory", "replay_safe", "max_event_iterations", "checkpoint_budget", "time_tolerance_ns"}, location)
                if not isinstance(entry.get("directory"), str): raise ConfigError("extracted FMU directory is required", location)
                if not isinstance(entry.get("replay_safe", False), bool): raise ConfigError("replay_safe must be an explicit boolean assurance", location)
                self.ids[name] = i
                self.models.append(None)
                self._ports.append(([], []))  # The native XML adapter supplies ports before compilation.
                continue
            if entry.get("type") == "composite":
                _reject_unknown(entry, {"name", "type", "composition", "inputs", "outputs", "max_progress_calls"}, location)
                if "composition" not in entry: raise ConfigError("composition is required", location)
                child = RuntimeSimulation(entry["composition"], location+".composition", self._depth+1, self._configuration_source)
                if (child.start, child.end) != (self.start, self.end):
                    raise ConfigError("child time interval must match parent", location)
                inputs, outputs = entry.get("inputs", {}), entry.get("outputs", {})
                for port, mapping in inputs.items():
                    _reject_unknown(mapping, {"child", "kind"}, location+".inputs."+port)
                    if mapping.get("kind") not in {"event", "sampled"} or not isinstance(mapping.get("child"), str):
                        raise ConfigError("input mapping needs child endpoint and event/sampled kind", location+".inputs."+port)
                    if child._input_kind(mapping["child"], location) != mapping["kind"]:
                        raise ConfigError("boundary kind differs from child port", location+".inputs."+port)
                for port, target in outputs.items():
                    if not isinstance(target, str): raise ConfigError("output mapping needs child endpoint", location+".outputs."+port)
                for port in [*inputs, *outputs]:
                    if not port or "." in port: raise ConfigError("boundary port name must be nonempty without dots", location)
                self.ids[name] = i
                self.models.append(None)
                self._children[name] = child
                self._ports.append((list(inputs), list(outputs)))
                continue
            _reject_unknown(entry, {"name", "type", "initial", "gain", "bias", "emit_events", "period", "phase"}, location)
            kinds = {"integrator": 1, "algebraic": 2, "counter": 3}
            if entry.get("type") not in kinds:
                raise ConfigError(f"unknown native participant type {entry.get('type')!r}; use a built-in type or load its runtime.plugins package", location)
            config = _v2("tempo_reference_config_t", kind=kinds[entry["type"]],
                         initial=_number(entry.get("initial", 0), location+".initial"),
                         gain=_number(entry.get("gain", 1), location+".gain"),
                         bias=_number(entry.get("bias", 0), location+".bias"),
                         emit_events=int(entry.get("emit_events", False)))
            if config.emit_events and config.kind != 3:
                raise ConfigError("emit_events requires counter", location)
            if ("period" in entry or "phase" in entry) and execution != "periodic":
                raise ConfigError("period/phase requires periodic execution", location)
            self.ids[name] = i
            self.models.append(config)
            self._ports.append((["in", "command"], ["out"]))
        if deployment.get("transport", "in_process") == "tcp":
            if self._children or any(model is None or model.kind == 2 for model in self.models):
                raise ConfigError("native process configuration currently supports reference counter/integrator leaves; remote composites/numerical/real-adapter deployment require another profile", "deployment")
            if mode == "optimistic":
                for name, participant in self.ids.items():
                    if self.models[participant].kind != 3:
                        raise ConfigError(f"distributed Time Warp participant '{name}' requires a restorable registered event-only adapter; integrator advances continuous state", f"participants[{participant}]")
            for i, connection in enumerate(raw.get("connections", [])):
                if connection.get("kind") != "event":
                    raise ConfigError("native process profile requires exact event connections", f"connections[{i}]")
            from .process_config import validate_topology
            validate_topology(deployment, self.ids)
        trace = raw.get("trace", {})
        _reject_unknown(trace, {"enabled", "capacity"}, "trace")
        self._trace_request = int(trace.get("capacity", 4096)) if trace.get("enabled", False) else 0

    def _input_kind(self, endpoint, location):
        try:
            name, port = endpoint.split(".")
            pid = self.ids[name]
            if pid in self._external_declarations:
                return self._external_declarations[pid].inputs[port].communication
            if self.configuration["participants"][pid]["type"] == "fmi3":
                if port == "__fmi_event": raise ConfigError("private FMI boundary port cannot be configured as an input", location)
                return "sampled"  # XML name/type validation is authoritative in native compilation.
            if port not in self._ports[pid][0]: raise KeyError(port)
            if name in self._children:
                return self.configuration["participants"][pid]["inputs"][port]["kind"]
            return "event" if port == "command" else "sampled"
        except (ValueError, KeyError, AttributeError):
            raise ConfigError("unknown input endpoint "+repr(endpoint), location) from None

    def _open_fmi(self, pid):
        from .fmi import native_library
        entry = self.configuration["participants"][pid]
        library = native_library()
        directory = Path(entry["directory"]).expanduser()
        if not directory.is_absolute():
            base = Path(self._configuration_source).resolve().parent if not self._configuration_source.startswith("<") else Path.cwd()
            directory = base / directory
        encoded = ffi.new("char[]", str(directory.resolve()).encode())
        config = _v2("tempo_fmi_config_t", directory=encoded, replay_safe=int(entry.get("replay_safe", False)),
            max_event_iterations=int(entry.get("max_event_iterations", 100)),
            checkpoint_budget=int(entry.get("checkpoint_budget", 1024*1024)),
            time_tolerance_ns=_number(entry.get("time_tolerance_ns", .001), "participants.fmi3.time_tolerance_ns"))
        pointer, error = ffi.new("tempo_fmi_t **"), ffi.new("char[1024]")
        result = library.tempo_fmi_open(config, pointer, error, 1024)
        if result < 0: raise ConfigError(ffi.string(error).decode(), "participants."+entry["name"])
        self._fmi[pid] = (library, pointer[0])
        self._unbound_fmi.add(pid)
        check(library.tempo_fmi_add_ports(pointer[0], self._spec, pid), "FMU ports "+entry["name"])

    def _bind_composite(self, name, pid):
        child = self._children[name]
        if "trace" not in child.configuration:
            child._trace_request = self._trace_request
        child.compile()
        entry = self.configuration["participants"][pid]
        maps = []
        for direction, key in enumerate(("inputs", "outputs")):
            records = []
            for parent_port, target in enumerate(entry.get(key, {}).values()):
                endpoint = target["child"] if direction == 0 else target
                port = ffi.new("tempo_port_desc_t *")
                check(lib.tempo_plan_find_port(child._plan, endpoint.encode(), direction, port), "composite "+name+" "+endpoint)
                records.append(dict(parent_port=parent_port, child_participant=port.participant_id, child_port=port.local_index))
            maps.append(ffi.new("tempo_boundary_map_t[]", records) if records else ffi.NULL)
        config = _v2("tempo_composite_config_t", inputs=maps[0], outputs=maps[1],
                     n_inputs=len(entry.get("inputs", {})), n_outputs=len(entry.get("outputs", {})),
                     max_progress_calls=int(entry.get("max_progress_calls", 10000)))
        kinds = [1 if mapping["kind"]=="event" else 2 for mapping in entry.get("inputs", {}).values()]
        execution = child.region["execution"]
        if execution == "event":
            if any(kind!=1 for kind in kinds): raise ConfigError("event composite requires exact boundary ports", name)
            rc = lib.tempo_event_composite_bind(self._runtime, pid, child._runtime, config)
        elif execution == "hybrid":
            array = ffi.new("tempo_communication_kind_t[]", kinds) if kinds else ffi.NULL
            rc = lib.tempo_hybrid_composite_bind_mixed(self._runtime, pid, child._runtime, config, array)
        elif execution == "time_stepped":
            if any(kind!=2 for kind in kinds): raise ConfigError("numerical composite requires sampled boundary ports", name)
            rc = lib.tempo_composite_bind(self._runtime, pid, child._runtime, config)
        else:
            raise ConfigError("periodic composite boundary is not implemented", name)
        self._native(rc, "bind composite "+name)
        child._borrowed = True

    def _native(self, result, operation):
        if result < 0:
            detail = ffi.string(lib.tempo_runtime_error(self._runtime)).decode() if self._runtime else operation
            for pid, (library, pointer) in self._fmi.items():
                adapter_error = ffi.string(library.tempo_fmi_error(pointer)).decode()
                if adapter_error: detail += "; " + self.configuration["participants"][pid]["name"] + ": " + adapter_error
            for pid, instance in self._external_instances.items():
                message = instance.error()
                if message: detail += "; " + self.configuration["participants"][pid]["name"] + ": " + message
            if self._deployment: detail += "; " + self._deployment.errors()
            raise TempoError(f"{self.source}: {operation}: {detail}", result)
        return result

    def _order(self):
        names = self.region.get("order", list(self.ids))
        if len(names) != len(self.ids) or set(names) != set(self.ids):
            raise ConfigError("order must name every participant exactly once", "regions[0].order")
        order = ffi.new("uint32_t[]", [self.ids[name] for name in names])
        self._owned.append(order)
        return order

    def _numerical(self):
        r = self.region
        coupling = r.get("coupling", "jacobi")
        iteration = r.get("iteration", "none")
        control = r.get("step_control", "fixed")
        if coupling not in {"jacobi", "gauss_seidel"} or iteration not in {"none", "fixed_point"} or control not in {"fixed", "step_doubling"}:
            raise ConfigError("unsupported coupling/iteration/step_control", "regions[0]")
        step = _time(r.get("step", "1ms"), "regions[0].step")
        return _v2("tempo_numerical_config_t", coupling=int(coupling=="gauss_seidel"),
            iterative=int(iteration=="fixed_point"), algebraic=int(r.get("algebraic", False)),
            max_iterations=int(r.get("max_iterations", 100)), step=step,
            absolute_tolerance=_number(r.get("absolute_tolerance", 1e-8), "regions[0].absolute_tolerance"),
            relative_tolerance=_number(r.get("relative_tolerance", 1e-6), "regions[0].relative_tolerance"),
            order=self._order(), order_count=len(self.ids), step_control=int(control=="step_doubling"),
            max_retries=int(r.get("max_retries", 16)), min_step=_time(r.get("min_step", 2), "regions[0].min_step"),
            max_step=_time(r.get("max_step", step), "regions[0].max_step"),
            error_absolute_tolerance=_number(r.get("error_absolute_tolerance", 1e-6), "regions[0].error_absolute_tolerance"),
            error_relative_tolerance=_number(r.get("error_relative_tolerance", 0), "regions[0].error_relative_tolerance"))

    def _policy_config(self):
        coord = self.configuration.get("coordination", {})
        if self.policy == "event": return ffi.NULL
        if self.policy == "numerical":
            return self._numerical()
        if self.policy == "hybrid":
            return _v2("tempo_hybrid_config_t", numerical=self._numerical()[0],
                       max_boundary_retries=int(self.region.get("max_boundary_retries", 32)))
        if self.policy == "conservative":
            return _v2("tempo_conservative_config_t", window=_time(coord.get("window", "1ms"), "coordination.window"), stall_limit=int(coord.get("stall_limit", 100)))
        if self.policy == "periodic":
            activations = []
            for i, entry in enumerate(self.configuration["participants"]):
                if "period" not in entry:
                    raise ConfigError("period is required for periodic participant", f"participants[{i}]")
                activations.append(dict(participant=i, period=_time(entry["period"], f"participants[{i}].period"), phase=_time(entry.get("phase", 0), f"participants[{i}].phase")))
            array = ffi.new("tempo_activation_t[]", activations)
            self._owned.append(array)
            return _v2("tempo_periodic_config_t", activations=array, count=len(activations), sample_phase=1)
        delays = []
        for i, rule in enumerate(coord.get("delays", [])):
            location = f"coordination.delays[{i}]"
            _reject_unknown(rule, {"source", "destination", "time", "microstep", "negative", "turns"}, location)
            def ident(key):
                name = rule.get(key, "*")
                if name == "*": return 2**32-1
                if name not in self.ids: raise ConfigError(f"unknown {key} {name!r}", location)
                return self.ids[name]
            delays.append(dict(source=ident("source"), destination=ident("destination"),
                receive=dict(time=_time(rule["time"], location+".time") if "time" in rule else 2**64-1, microstep=int(rule.get("microstep", 0))),
                negative=int(rule.get("negative", False)), delay_turns=int(rule.get("turns", 0))))
        array = ffi.new("tempo_timewarp_delay_t[]", delays) if delays else ffi.NULL
        self._owned.append(array)
        self._timewarp_statistics = ffi.new("tempo_timewarp_stats_t *")
        self._owned.append(self._timewarp_statistics)
        return _v2("tempo_timewarp_config_t", statistics=self._timewarp_statistics, max_records=int(coord.get("max_records", 4096)),
            max_frames=int(coord.get("max_frames", 4096)), max_bytes=int(coord.get("max_bytes", 16*1024*1024)),
            max_lead=_time(coord.get("max_lead", self.end-self.start), "coordination.max_lead"),
            forward_batch=int(coord.get("forward_batch", 8)), reverse_delivery=int(coord.get("reverse_delivery", False)),
            duplicate_positive=int(coord.get("duplicate_positive", False)), duplicate_negative=int(coord.get("duplicate_negative", False)),
            order=self._order(), order_count=len(self.ids), delays=array, delay_count=len(delays))

    def prepare_plan(self):
        return self.compile(_plan_only=True)

    def compile(self, _plan_only=False):
        if self._runtime or (self._plan and _plan_only): return self
        try:
            if not self._plan:
                self._spec = lib.tempo_spec_new()
                if not self._spec: raise MemoryError("tempo spec")
                check(lib.tempo_spec_set_policy(self._spec, self.policy.encode()), "select policy")
                check(lib.tempo_spec_set_end_time(self._spec, self.end), "end time")
                for name in self.ids:
                    pid = ffi.new("uint32_t *")
                    check(lib.tempo_spec_add_participant(self._spec, name.encode(), b"reference", pid), "participant "+name)
                    if self.configuration["participants"][pid[0]]["type"] == "fmi3":
                        self._open_fmi(pid[0])
                        continue
                    for direction, ports in enumerate(self._ports[pid[0]]):
                        for port in ports:
                            port_type, capacity = lib.TEMPO_TYPE_FLOAT64, 0
                            if pid[0] in self._external_declarations:
                                declaration = self._external_declarations[pid[0]]
                                metadata = (declaration.inputs if direction==0 else declaration.outputs)[port]
                                port_type, capacity = int(PortType.parse(metadata.type)), metadata.max_bytes
                            check(lib.tempo_spec_add_port(self._spec, pid[0], port.encode(), direction, port_type, capacity, ffi.NULL), "port "+name+"."+port)
                for i, entry in enumerate(self.configuration.get("connections", [])):
                    location = f"connections[{i}]"
                    _reject_unknown(entry, {"from", "to", "kind", "delay", "sampling"}, location)
                    if not {"from", "to", "kind", "delay"} <= entry.keys():
                        raise ConfigError("from, to, kind and explicit physical delay are required", location)
                    kind = entry["kind"]
                    if kind not in {"event", "sampled"} or entry.get("sampling") != ("constant" if kind=="sampled" else None):
                        raise ConfigError("event forbids sampling; sampled requires sampling='constant'", location)
                    if self._input_kind(entry["to"], location) != kind:
                        raise ConfigError("reference event input is command; sampled input is in", location)
                    config = _v2("tempo_connection_config_t", kind=1 if kind=="event" else 2, sampling=int(kind=="sampled"), delay=_time(entry["delay"], location+".delay"))
                    check(lib.tempo_spec_connect(self._spec, entry["from"].encode(), entry["to"].encode(), config, ffi.NULL), location)
                diagnostic = ffi.new("tempo_diagnostics_t *")
                self._plan = lib.tempo_compile(self._spec, diagnostic)
                if not self._plan: raise CompileError(diagnostic[0])
                for pid in self._fmi:
                    groups = []
                    for direction, counter in ((0, lib.tempo_plan_n_inputs), (1, lib.tempo_plan_n_outputs)):
                        ports = []
                        for index in range(counter(self._plan, pid)):
                            port = ffi.new("tempo_port_desc_t *")
                            check(lib.tempo_plan_local_port(self._plan, pid, direction, index, port), "FMU port metadata")
                            ports.append(ffi.string(port.name).decode())
                        groups.append(ports)
                    self._ports[pid] = tuple(groups)
            if _plan_only: return self
            settings = self.configuration["runtime"]
            config = _v2("tempo_runtime_config_t", start=self.start, end=self.end,
                work_budget=int(settings.get("work_budget", 32)), max_microsteps=int(settings.get("max_microsteps", 100)),
                max_pending=int(settings.get("max_pending", 4096)), max_payload=int(settings.get("max_payload", 4096)), diagnostic_capacity=self._trace_request)
            self._runtime = lib.tempo_runtime_new(self._plan, config)
            if not self._runtime: raise TempoError("invalid runtime limits or allocation failure")
            if self.configuration.get("deployment", {}).get("transport") == "tcp":
                from .process_config import ProcessDeployment
                self._deployment = ProcessDeployment(self)
                self._deployment.start()
            else:
                for i, model in enumerate(self.models):
                    if i in self._external_declarations:
                        from .native import NativeInstance
                        instance = self._external_declarations[i].create()
                        if not isinstance(instance, NativeInstance): raise ConfigError("native create did not return NativeInstance", "participants."+str(i))
                        self._external_instances[i] = instance
                        self._native(lib.tempo_runtime_bind(self._runtime, i, instance.adapter, instance.state), "bind native participant "+str(i))
                        instance.bound = True
                        continue
                    if i in self._fmi:
                        library, pointer = self._fmi[i]
                        self._native(lib.tempo_runtime_bind(self._runtime, i, library.tempo_fmi_adapter(pointer), pointer), "bind FMI participant "+str(i))
                        self._unbound_fmi.remove(i)
                        continue
                    if model is None:
                        self._bind_composite(self.configuration["participants"][i]["name"], i)
                        continue
                    pointer = ffi.new("tempo_reference_t **")
                    check(lib.tempo_reference_new(model, pointer), "reference participant "+str(i))
                    rc = lib.tempo_runtime_bind(self._runtime, i, lib.tempo_reference_adapter(pointer[0]), pointer[0])
                    if rc < 0: lib.tempo_reference_free(pointer[0])
                    self._native(rc, "bind participant "+str(i))
            for i, entry in enumerate(self.configuration.get("events", [])):
                location = f"events[{i}]"
                _reject_unknown(entry, {"to", "time", "microstep", "value"}, location)
                if not {"to", "time", "value"} <= entry.keys(): raise ConfigError("to, time and value required", location)
                if self._input_kind(entry["to"], location) != "event":
                    raise ConfigError("reference exact input is command", location)
                port = ffi.new("tempo_port_desc_t *")
                check(lib.tempo_plan_find_port(self._plan, entry["to"].encode(), 0, port), location)
                value, payload_owner = _configured_payload(entry["value"], int(port.type), location+".value")
                tag = ffi.new("tempo_tag_t *", dict(time=_time(entry["time"], location+".time"), microstep=int(entry.get("microstep", 0))))
                self._native(lib.tempo_runtime_inject(self._runtime, port.participant_id, port.local_index, tag[0], value), location)
            self._owned.append(self._policy_config())
            descriptor = getattr(lib, "tempo_"+("timewarp" if self.policy=="time_warp" else self.policy)+"_policy")()
            self._native(lib.tempo_runtime_start(self._runtime, descriptor, self._owned[-1]), "start policy "+self.policy)
            return self
        except (TypeError, ValueError, OverflowError) as exc:
            try: self.close()
            except BaseException as cleanup: exc.add_note("cleanup: "+str(cleanup))
            if isinstance(exc, ConfigError): raise
            raise ConfigError(str(exc), self.source) from None
        except BaseException as exc:
            try: self.close()
            except BaseException as cleanup: exc.add_note("cleanup: "+str(cleanup))
            raise

    def describe(self):
        self.compile()
        bounds = "declared_bounds" if self.policy=="conservative" else "complete_registered_work" if self.policy in {"event", "time_warp", "periodic"} else "restorable_numerical_trials"
        result = [f"V2 region {self.region.get('name', 'root')}: policy={self.policy}, interval=[{self.start},{self.end}) ns",
                  f"transport={self.configuration.get('deployment', {}).get('transport', 'in_process')}; bounds={bounds}; compatibility=none; physical delays explicit",
                  "settings="+json.dumps(self.region, sort_keys=True)]
        if self._deployment:
            result.append("broker topology="+json.dumps(self._deployment.topology, sort_keys=True))
            if self.policy == "time_warp":
                result.append("commitment=all-worker prepare/commit acknowledgments; dispatcher=serialized authority; worker profile=3; wire version=2")
        for name, pid in self.ids.items():
            caps = ffi.new("tempo_capabilities_v2_t *")
            self._native(lib.tempo_runtime_capabilities(self._runtime, pid, caps), "capabilities")
            if name in self._children:
                result.append("child director "+name+":\n"+"\n".join("  "+line for line in self._children[name].describe().splitlines()))
            result.append(f"participant {name}: {self.configuration['participants'][pid]['type']}; capabilities={'|'.join(f.name for f in Feature if caps.features & int(f))} (0x{caps.features:x}); resolution={caps.resolution} ns")
        for entry in self.configuration.get("connections", []):
            result.append(f"{entry['from']} -> {entry['to']}: {entry['kind']}, delay={_time(entry['delay'], 'connection')} ns, sampling={entry.get('sampling', 'none')}, conversion=none")
        return "\n".join(result)+"\n"

    def run(self, until=None):
        self.compile()
        if until is not None:
            self._native(lib.tempo_runtime_set_limit(self._runtime, _time(until, "until")), "execution limit")
        try:
            result = self._native(lib.tempo_runtime_run(self._runtime), "run")
        except BaseException as exc:
            try: self._stop_external()
            except BaseException as cleanup: exc.add_note("external cleanup: "+str(cleanup))
            raise
        self._finished = result == 2
        if self._finished and self._deployment:
            try: self._deployment.finish()
            except Exception:
                self._finished = False
                raise
        if self._finished: self._stop_external()
        return self

    def output(self, name, port="out"):
        self.compile()
        value = ffi.new("tempo_payload_t *")
        self._native(lib.tempo_runtime_value(self._runtime, self.ids[name], 1, self._ports[self.ids[name]][1].index(port), value), "output "+name)
        return _payload_value(value[0])

    @property
    def now(self):
        if not self._runtime: return self.start
        if self._finished and not self.region.get("algebraic", False): return self.end
        clocks = ffi.new("tempo_progress_state_t *")
        times = []
        for pid in self.ids.values():
            self._native(lib.tempo_runtime_clocks(self._runtime, pid, clocks), "clocks")
            times.append(clocks.reached.reached.time)
        return min(times)

    @property
    def finished(self): return self._finished

    @property
    def stats(self):
        if not self._runtime: return {}
        value = lib.tempo_runtime_statistics(self._runtime)
        result = {name: int(getattr(value, name)) for name, _ in ffi.typeof(value).fields}
        if self._timewarp_statistics:
            snapshot = self._timewarp_statistics[0]
            result.update({"timewarp_"+name: int(getattr(snapshot, name))
                           for name, _ in ffi.typeof(snapshot).fields if name != "gvt"})
            result["timewarp_gvt_ns"] = int(snapshot.gvt.time)
            result["timewarp_gvt_microstep"] = int(snapshot.gvt.microstep)
        if self._deployment: result.update(self._deployment.statistics)
        return result

    @property
    def trace(self):
        if not self._runtime: return None
        diagnostics, regions = [], []
        dropped = 0
        enabled = False
        def collect(sim, scope):
            nonlocal dropped, enabled
            enabled |= bool(sim._trace_request)
            names = list(sim.ids)
            semantic_ids = []
            for pid in range(len(names)):
                identity = ffi.new("uint32_t *")
                check(lib.tempo_runtime_semantic_id(sim._runtime, pid, identity), "trace semantic identity")
                semantic_ids.append(int(identity[0]))
            routes = []
            for index in range(lib.tempo_plan_n_routes(sim._plan)):
                route = ffi.new("tempo_route_t *")
                check(lib.tempo_plan_route(sim._plan, index, route), "trace route")
                source = lib.tempo_plan_port(sim._plan, 1, route.src_global)
                destination = lib.tempo_plan_port(sim._plan, 0, route.dst_global)
                routes.append(dict(index=index, connection=int(route.connection_id),
                    source=names[route.src_participant]+"."+ffi.string(source.name).decode(),
                    destination=names[route.dst_participant]+"."+ffi.string(destination.name).decode(),
                    delay_ns=int(route.delay)))
            lost = int(lib.tempo_runtime_statistics(sim._runtime).diagnostic_dropped)
            dropped += lost
            regions.append(dict(scope=scope, name=sim.region.get("name", "root"), policy=sim.policy, settings=copy.deepcopy(sim.region),
                epoch=int(lib.tempo_runtime_epoch(sim._runtime)), participants=names, semantic_ids=semantic_ids,
                director_participants=list(sim._children), routes=routes,
                diagnostic_capacity=sim._trace_request, diagnostic_dropped=lost))
            count = ffi.new("size_t *")
            records = lib.tempo_runtime_observations(sim._runtime, count)
            for record in records[0:count[0]]:
                pid = int(record.participant)
                try: kind_name = ObservationKind(record.kind).name.lower()
                except ValueError: kind_name = "extension"
                diagnostics.append(dict(kind=int(record.kind), kind_name=kind_name, scope=scope,
                    region=sim.region.get("name", "root"), policy=sim.policy,
                    participant=pid, participant_name=names[pid] if pid < len(names) else None,
                    tag=[int(record.tag.time), int(record.tag.microstep)], instance=int(record.instance),
                    trial=int(record.trial), value=float(record.value)))
            for name, child in sim._children.items():
                collect(child, scope+[name])
        collect(self, [])
        transport = self._deployment.trace() if self._deployment else None
        if transport: dropped += transport["diagnostic_dropped"]
        return RuntimeTrace(diagnostics, self.committed_events, dropped, regions, transport,
                            ffi.string(lib.tempo_runtime_error(self._runtime)).decode() or None) if enabled else None

    @property
    def committed_events(self):
        if not self._runtime: return []
        result = []
        identities = {}
        for i in range(lib.tempo_runtime_committed_count(self._runtime)):
            r = lib.tempo_runtime_committed_event(self._runtime, i)
            result.append(dict(source=int(r.order.source), destination=int(r.order.destination),
                source_port=int(r.source_port), destination_port=int(r.destination_port), cause=identities.get(int(r.cause)),
                production=[int(r.production.time), int(r.production.microstep)],
                receive=[int(r.receive.time), int(r.receive.microstep)],
                order=[int(r.order.source), int(r.order.destination), int(r.order.emission), int(r.order.port)],
                type=int(r.value.type), value=_payload_value(r.value)))
            identities[int(r.instance)] = i
        return result

    def reset(self):
        self.compile()
        self._native(lib.tempo_runtime_reset(self._runtime), "reset")
        self._finished = False
        return self

    def _stop_external(self):
        # Setup-owned processes stop after the final native callback, never per event.
        error = None
        for cleanup in ([child._stop_external for child in self._children.values()] +
                        [instance.stop for instance in self._external_instances.values()]):
            try: cleanup()
            except BaseException as exc:
                if error is None: error = exc
        if error: raise error

    def close(self):
        if not self._borrowed: lib.tempo_runtime_free(self._runtime)
        if self._deployment:
            self._deployment.close()
            self._deployment = None
        error = None
        for cleanup in ([child.close for child in self._children.values()] +
                        [instance.close for instance in self._external_instances.values()]):
            try: cleanup()
            except BaseException as exc:
                if error is None: error = exc
        self._borrowed = False
        self._external_instances.clear()
        for pid in self._unbound_fmi:
            library, pointer = self._fmi[pid]
            library.tempo_fmi_free(pointer)
        self._fmi.clear()
        self._unbound_fmi.clear()
        lib.tempo_plan_free(self._plan)
        lib.tempo_spec_free(self._spec)
        self._runtime = self._plan = self._spec = ffi.NULL
        self._owned.clear()
        self._timewarp_statistics = ffi.NULL
        self._finished = False
        if error: raise error

    def __enter__(self): return self
    def __exit__(self, *unused): self.close()


class RuntimeTrace:
    """Copied V2 diagnostics plus committed semantic records, exported as JSON."""
    def __init__(self, diagnostics, committed, dropped, regions=None, transport=None, failure=None):
        self.records, self.committed, self.dropped = diagnostics, committed, dropped
        self.regions = regions or []
        self.transport = transport
        self.failure = failure
    def __len__(self): return len(self.records)
    def dump(self, limit=50): return json.dumps(self.records[:limit], indent=2)
    def save(self, path):
        Path(path).write_text(json.dumps(dict(schema="tempo-runtime-v2", interval="half_open",
            diagnostic_dropped=self.dropped, diagnostics=self.records, regions=self.regions, transport=self.transport,
            committed_events=self.committed, failure=self.failure), indent=2)+"\n")


def _payload_value(value):
    if value.type == 0: return bool(value.scalar.b)
    if value.type == 1: return int(value.scalar.i64)
    if value.type == 2: return float(value.scalar.f32)
    if value.type == 3: return float(value.scalar.f64)
    return bytes(ffi.buffer(value.bytes, value.size)).hex()


def _configured_payload(value, kind, location):
    payload = ffi.new("tempo_payload_t *", dict(type=kind))
    owner = None
    if kind == 0:
        if not isinstance(value, bool): raise ConfigError("BOOL input requires true/false", location)
        payload.scalar.b = value
    elif kind == 1:
        if isinstance(value, bool) or not isinstance(value, int) or not -(2**63) <= value < 2**63:
            raise ConfigError("INT64 input requires a signed 64-bit integer", location)
        payload.scalar.i64 = value
    elif kind in (2, 3):
        number = _number(value, location)
        if kind == 2:
            payload.scalar.f32 = number
            if not math.isfinite(payload.scalar.f32): raise ConfigError("FLOAT32 overflow", location)
        else: payload.scalar.f64 = number
    elif kind == 4:
        if not isinstance(value, str): raise ConfigError("byte input requires hexadecimal text", location)
        try: data = bytes.fromhex(value)
        except ValueError as exc: raise ConfigError(str(exc), location) from None
        owner = ffi.new("uint8_t[]", data)
        payload.bytes, payload.size = owner, len(data)
    return payload, owner
