"""FastDyn as a tempo participant.

FastDyn can hand its clock to an external process: the patched QEMU exposes a
virtual-time budget over QMP, so a master grants the guest a slice of virtual
time and the guest executes exactly that far and pauses itself. See
``docs/CoSimulationSlave.md`` in the FastDyn tree.

That is precisely tempo's participant contract, so the adapter is thin:

    tempo:    advance_to(T)
    FastDyn:  run-for(T - now), wait for STOP, query-budget

Two properties of the real interface need care, and they are the reason this
file is longer than the mapping above.

**Slices overshoot.** The guest halts at a translation-block boundary at or
after the deadline, so a slice can run slightly long -- measured at up to
about 250 us on a 20 ms slice, and jittering by ~150 us between runs because
the pause is serviced by QEMU's main loop. tempo rejects *any* overshoot,
because a participant that runs past its target may have computed with inputs
that were about to change. Both are right: FastDyn cannot stop on a nanosecond
and tempo cannot pretend it did.

The resolution is a **guard band**. The adapter asks for ``target - guard``,
so the guest's actual stop lands inside ``[target - guard, target]`` and never
past the horizon tempo granted. The guard belongs here rather than in the
scheduler: it is a property of how QEMU stops, and the scheduler is not
allowed to know what QEMU is (Rule 1). If the guest ever overshoots the guard
too, that is reported rather than absorbed -- an assumption that has stopped
holding is worth an error.

**The budget only moves forward.** There is no rewind, so this participant
does not advertise ``RESET``. tempo checks that before the run, which means a
federation that needs reset fails during setup instead of silently
desynchronizing.
"""

from __future__ import annotations

import os
import sys
from pathlib import Path

from tempo import Capability, ExternalParticipant, StopReason, parse_duration

#: Where to find FastDyn's own master client. It is reused rather than
#: reimplemented: it already handles QMP capability negotiation, event
#: buffering, and the SHUTDOWN case, and it has protocol tests.
# examples/fastdyn/ -> examples/ -> the repo root -> its parent, where a
# sibling FastDyn checkout normally lives.
_SIBLING = Path(__file__).resolve().parents[2].parent / "fastdyn"
FASTDYN_ROOT = Path(os.environ.get("FASTDYN_ROOT", _SIBLING))


def load_budget_master():
    """Import ``BudgetMaster`` from the FastDyn tree.

    Kept as a function so the import error is actionable, and so the rest of
    this module can be imported (and tested) without FastDyn present.
    """
    utils = FASTDYN_ROOT / "utils"
    if not (utils / "fastdyn_cosim.py").is_file():
        raise ImportError(
            f"could not find fastdyn_cosim.py under {utils}.\n"
            "Set FASTDYN_ROOT to the FastDyn checkout, e.g.\n"
            "  FASTDYN_ROOT=/path/to/fastdyn python examples/fastdyn/demo.py"
        )
    if str(utils) not in sys.path:
        sys.path.insert(0, str(utils))
    from fastdyn_cosim import BudgetMaster, CosimError  # noqa: E402

    return BudgetMaster, CosimError


class FastDynSlave(ExternalParticipant):
    """A FastDyn/QEMU instance whose virtual clock tempo owns.

    Parameters
    ----------
    qmp_socket:
        The guest's QMP socket. The FastDyn config must set ``qmp_socket`` and
        ``stop_on_start = true``.
    exact:
        Use FastDyn's ``exact_budget_stop`` mode, in which the guest halts
        precisely on each deadline instead of at the first translation-block
        boundary after it. Needs a FastDyn carrying that option. With it, the
        guard band is unnecessary, ``advance_to`` reaches its target exactly,
        and the quantum has no floor.
    guard:
        How much earlier than the target to stop, to absorb the guest's
        translation-block overshoot. Must be larger than the worst overshoot
        the guest actually produces, and smaller than the federation's
        quantum -- otherwise there is no room left to make progress. Defaults
        to 1 ms normally and to zero when *exact* is set.
    connect_timeout:
        How long to wait for the socket to appear, in seconds. The slave is
        usually started by hand in another terminal, so this is generous.
    slice_timeout:
        How long to wait for one slice to finish, in seconds. Generous on
        purpose: a busy-waiting firmware under icount can cost seconds of host
        time per virtual millisecond, and a timeout here looks like a hang
        rather than a slow guest.
    master:
        An already-connected master, for testing against a fake QMP server.

    Output ports
    ------------
    ``guest_time``
        Virtual time the guest has actually reached, in nanoseconds.
    ``overshoot``
        How far past its own cumulative budget the guest stopped on the last
        slice. Real measured jitter from a real QEMU, published into the
        federation so another participant can watch it.
    """

    kind = "fastdyn"

    def __init__(
        self,
        name: str,
        qmp_socket: str = "/tmp/fastdyn-cosim.qmp",
        *,
        guard: "int | str | None" = None,
        exact: bool = False,
        connect_timeout: float = 30.0,
        slice_timeout: float = 600.0,
        master=None,
        verbose: bool = False,
    ) -> None:
        super().__init__(
            name,
            outputs={"guest_time": "int64", "overshoot": "int64"},
            # EARLY_RETURN only. The guard band means this participant almost
            # always stops short, so tempo must expect that. No RESET: the
            # budget is monotonic and a slice cannot be replayed.
            capabilities=Capability.EARLY_RETURN,
        )
        self.qmp_socket = qmp_socket
        self.exact = bool(exact)
        # In exact mode the guest halts precisely on its deadline, so there is
        # nothing to absorb and the guard band is pure lost resolution.
        if guard is None:
            guard = 0 if self.exact else "1ms"
        self.guard = parse_duration(guard)
        if self.guard == 0 and not self.exact:
            raise ValueError(
                "guard must be greater than zero unless exact=True; without "
                "exact_budget_stop the guest halts at the first translation-block "
                "boundary at or after its deadline, not on the deadline"
            )
        self.connect_timeout = connect_timeout
        self.slice_timeout = slice_timeout
        self.verbose = verbose

        self._master = master
        self._owns_master = master is None
        self._cosim_error = None

        # Measurements, for the demo's report.
        self.slices = 0
        self.blocked_windows = 0
        self.granted_ns = 0
        self.overshoot_max = 0
        self.overshoot_total = 0
        self.finished = False

    # --- lifecycle --------------------------------------------------------

    def on_initialize(self) -> None:
        BudgetMaster, CosimError = load_budget_master()
        self._cosim_error = CosimError
        if self._master is None:
            options = {
                "connect_timeout": self.connect_timeout,
                "slice_timeout": self.slice_timeout,
            }
            if self.exact:
                options["exact_stop"] = True
            try:
                self._master = BudgetMaster(self.qmp_socket, **options)
            except TypeError as error:
                raise RuntimeError(
                    f"{self.name}: this FastDyn's BudgetMaster does not support "
                    f"exact_stop ({error}). Exact-stop mode needs the QEMU patch "
                    "and plugin rebuilt; see fastdyn-response-exact-stop.md."
                ) from None
            self._master.connect()

        start = int(self._master.time_ns)
        if start != 0:
            # tempo's clock starts at zero, so a guest that has already run is
            # silently offset. Better to refuse than to produce a federation
            # whose participants disagree about what "now" means.
            raise RuntimeError(
                f"{self.name}: the guest is already at {start} ns, but tempo's "
                "logical time starts at 0. Set stop_on_start = true in the "
                "FastDyn config so the guest executes nothing until granted "
                "budget (the start_budgeting virtual leaves a boot prefix "
                "outside the co-simulation)."
            )
        self.write_output("guest_time", 0)
        self.write_output("overshoot", 0)

    def on_destroy(self) -> None:
        if self._master is not None and self._owns_master:
            self._master.close()
        self._master = None

    # --- the contract -----------------------------------------------------

    def on_advance_to(self, target_ns: int) -> tuple[int, StopReason]:
        # Two different quantities, and confusing them is the trap this whole
        # interface sets. `time_ns` is where the guest actually got to;
        # `budget_ns` is the cumulative deadline, which is the sum of
        # everything granted and therefore *lags* time_ns by the last
        # overshoot.
        now = int(self._master.time_ns)
        budget = int(self._master.budget_ns)

        if self.finished:
            return now, StopReason.FINISHED
        if target_ns <= now:
            # The guest is already at or past this target, which happens
            # because it always stops a little short of the previous one.
            return now, StopReason.TARGET_REACHED

        deadline = target_ns - self.guard
        if deadline <= now:
            # The window is narrower than the guard band, so there is no slice
            # that can be granted safely. BLOCKED is the honest reason: this
            # participant cannot progress until it is given a wider window.
            # It also tells the scheduler not to hold the whole federation at
            # the guest's clock, which matters at the very end of a run --
            # the last `guard` of logical time is never executable.
            self.blocked_windows += 1
            return now, StopReason.BLOCKED

        # Grant relative to the *budget*, not to where the guest got to.
        #
        # QEMU adds the grant to its cumulative deadline, so a grant computed
        # from `now` under-shoots by the last overshoot -- and once the
        # shortfall exceeds the slice, the new deadline lands behind the guest.
        # The budget is then already exhausted the moment it is granted, and
        # the guest never emits another STOP: it pauses at 0% CPU and the
        # master waits forever. That is a real hang, observed on a real guest,
        # and it is the same mistake as measuring overshoot against the
        # master's own arithmetic -- reconcile against what the guest reports.
        slice_ns = deadline - budget
        if slice_ns <= 0:
            self.blocked_windows += 1
            return now, StopReason.BLOCKED
        try:
            reached = int(self._master.run_slice(slice_ns))
        except self._cosim_error as error:
            message = str(error)
            if "shut down" in message:
                # The firmware ran to completion. That is a participant that
                # will never progress again, not a failure.
                self.finished = True
                if self.verbose:
                    print(f"  [{self.name}] firmware finished at {now} ns")
                return now, StopReason.FINISHED
            raise

        self.slices += 1
        self.granted_ns += slice_ns

        # Measure overshoot against the guest's own cumulative deadline, not
        # against the deadline computed here.
        #
        # QEMU's total_budget is the sum of everything granted, so a slice that
        # ran long is absorbed by shortening the next one -- and a master that
        # measures against its own arithmetic sees that absorption as a
        # *negative* overshoot, which is meaningless. FastDyn's own
        # documentation is explicit: reconcile against the reported time, never
        # against the sum of what you asked for.
        overshoot = reached - int(self._master.budget_ns)
        if overshoot > 0:
            self.overshoot_total += overshoot
            self.overshoot_max = max(self.overshoot_max, overshoot)

        if reached > target_ns:
            # The guard band was too small. Absorbing this silently would mean
            # the guest computed past a time tempo had promised it would not.
            raise RuntimeError(
                f"{self.name}: the guest reached {reached} ns for a target of "
                f"{target_ns} ns, overshooting the {self.guard} ns guard band by "
                f"{reached - target_ns} ns.\n"
                "Increase guard= (and keep it well below the federation's "
                "quantum).\n"
                "Overshoot is the instructions the guest retires between its "
                "deadline timer firing and the stop landing at a "
                "translation-block boundary. Measured on one machine it sits in "
                "a 0-200 us band, insensitive to host load and to a second guest "
                "-- but a 1.3 ms outlier was seen once, on the first slice after "
                "resume, and never reproduced. Size the guard for the worst you "
                "observe plus margin."
            )

        if self.verbose:
            print(
                f"  [{self.name}] granted {slice_ns:>9} ns  reached {reached:>10} ns"
                f"  overshoot {overshoot:>7} ns"
            )

        self.write_output("guest_time", reached)
        self.write_output("overshoot", overshoot)

        # Reaching exactly the target is not possible with a guard band, so
        # this participant reports an early return almost every window. That
        # is honest: it really did stop short, and the scheduler handles it.
        reason = (
            StopReason.TARGET_REACHED if reached >= target_ns else StopReason.EVENT
        )
        return reached, reason

    # --- reporting --------------------------------------------------------

    @property
    def guest_time(self) -> int:
        return 0 if self._master is None else int(self._master.time_ns)

    @property
    def overshoot_mean(self) -> float:
        return self.overshoot_total / self.slices if self.slices else 0.0

    def report(self) -> str:
        return (
            f"{self.name}: {self.slices} slices, {self.granted_ns} ns granted, "
            f"guest reached {self.guest_time} ns; overshoot max {self.overshoot_max} ns, "
            f"mean {self.overshoot_mean:.0f} ns, guard {self.guard} ns"
            f"{' (exact stops)' if self.exact else ''}, "
            f"{self.blocked_windows} window(s) too narrow to grant"
        )
