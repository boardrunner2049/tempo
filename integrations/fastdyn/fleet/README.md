# One-file simulator fleet

`fleet.toml` is a single experiment definition: 200 independently instantiated
FMUs, 20 managed FastDyn guests, a conservative director and tracing. Replace
the installation/model paths (FMU directory, native adapter, QEMU, firmware and
FastDyn core plugin) with your built artifacts. The FMI fixture under
`build/tests/fmus/normal` and repository `world_rlc_gpio.elf` were used for the
live scale check. Dependencies must be installed once; no guest startup commands
are needed for a run.

Start it from your application:

```python
from tempo.config import load_toml

with load_toml("fleet.toml") as simulation:
    simulation.run()  # launches all guests, runs native policies, stops guests
    simulation.trace.save("results.json")
    print(simulation.stats)
```

`tempo-run fleet.toml --stats --trace results.json` is an optional equivalent
entry point, not one command per simulator. The same dictionary works with
`from_dict`. Use the FastDyn Python environment containing the optional native
Tempo adapter. Its setup-only launcher calls FastDyn's public `run_config`;
QMP stepping and event handling remain native.

Each `launch` owns a private temporary directory, Unix socket, file-backed RAM
and subprocess session. Standard binary/library input paths resolve relative
to the experiment (or referenced machine file). Managed output paths override
socket, monitor and memory-file settings to prevent accidental sharing. An
inherited FastDyn single-guest QMP override is removed. Stop-on-start and exact
budget mode are required; explicit false values fail setup. Startup is bounded
by `launch.timeout_ms`; adapter I/O uses the participant's separate `timeout_ms`.

Guests stop on successful final completion, native execution failure, setup
failure or context exit. A partial `run(until=...)` keeps guests alive for the
next segment. Native adapters are destroyed by the runtime; setup-owned
processes are stopped/reaped exactly once. Parent pipe EOF also interrupts the
private launcher group after controller exit. A bounded forced shutdown removes
surviving helpers. Socket/RAM/temp files are removed. Optional `log_directory`
retains uniquely named launch logs, rendered configurations and timing logs;
initial startup errors include the tail of the launch log.

Instead of embedding `launch.machine`, use
`launch = { configuration = "machines/controller.toml" }` to reference an
existing FastDyn machine file. Choose exactly one of these or `qmp_socket`.
Explicit `qmp_socket` retains attach-only behavior: Tempo does not kill a guest
it did not launch. Managed guests are single-run/nonrestorable; create a new
simulation to restart them.

## Wiring and policies

`count` expands participants, connections or initial events before plan
compilation. Indices are zero-based; every `{index}` in that entry's string
values is replaced. Repeated participant names must include `{index}`.
Expansion is bounded to 10,000 entries per section. Each expanded instance has
separate state, even when it shares one FMU binary or machine template.

Connections and policies retain the existing runtime schema and capability
validation. For example, a numerical FMU region can wire repeated sampled ports:

```toml
[[connections]]
count = 200
from = "plant{index}.x"
to = "plant{index}.u"
kind = "sampled"
sampling = "constant"
delay = "0ns"
```

That example requires a compatible numerical/hybrid policy and real FMU port
names; it is not a connection to add to this event-only scale fixture. The scale
fixture deliberately runs independent FMUs/guests under conservative grants.
It proves fleet lifecycle and actual reached times, not new device coupling.
For coupled FMU numerical examples see `examples/runtime/numerical.toml` and
`fmi.toml`, with the same participant repetition syntax.

Launching guests does not manufacture new adapter capabilities: the present
FastDyn adapter still has no GPIO input ports or full restoration. Coupled
numerical regions cannot include that nonrestorable adapter. Sampled connections
need numerical policies; mixed director boundaries and process placement retain
the documented support matrix. An unsupported connection fails rather than
being ignored or rescheduled with invented delay.

For large RAM-backed fleets, `launch.work_root` can select an existing scratch
directory (for example `/dev/shm` on Linux, with sufficient capacity). The default
is the system temporary directory. This changes host storage only; it does not
change simulated delay or grants. The final live verification used `/dev/shm`
after the shared host's disk-backed memory files encountered I/O throttling.
The template uses 60-second wall-clock startup/I/O limits; these are failure
bounds, not simulation timing settings.

To repeat the optional integration assertions against a rendered configuration:

```sh
python integrations/fastdyn/fleet/verify.py fleet.toml --result fleet-result.json
```

The verifier requires tracing enabled and verifies each guest's actual reached
tag, every QEMU PID's reclamation, launcher exit and removal of private files.

`python integrations/fastdyn/fleet/verify_owner_exit.py fleet.toml` separately
selects one managed guest and abruptly exits its controller, verifying pipe-EOF
cleanup without relying on a Python context manager. Run it only as an explicit
integration test; it does not execute the configured fleet simulation.
