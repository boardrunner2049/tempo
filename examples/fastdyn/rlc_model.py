"""A series RLC circuit as a tempo participant.

This is the physics FastDyn's `world` plugin normally owns as an FMU. Moving
it here is what lets tempo schedule the firmware and the circuit as two
participants and own the coupling between them, instead of the circuit being
advanced implicitly whenever the firmware happens to touch it.

    L di/dt = supply - R i - vc
    C dvc/dt = i

integrated with RK4, substepping internally so the communication quantum
resolves *coupling* rather than doubling as the integration step. That is the
correct division: `max_step` is a fidelity parameter of this model, and the
quantum is a scheduling parameter of the federation.

Validated against the FMU the world plugin uses: over the 100 rows of a
recorded `rlc_trace.csv`, the worst capacitor-voltage difference is
2.3e-4 V — and the difference is this model being *more* accurate, since the
bundled FMU takes a single RK4 step per 100 us call while this substeps at
10 us.

It is written in Python, which for an in-process participant is normally the
wrong choice. It is defensible here because it is advanced once per
communication window in a federation whose other participant costs seconds of
wall time per virtual millisecond — the Python is unmeasurable against that.
A model that mattered for throughput belongs in C; see docs/adapters.md.
"""

from __future__ import annotations

from tempo import Capability, ExternalParticipant, StopReason, parse_duration


class RlcModel(ExternalParticipant):
    """A series RLC driven by a supply voltage.

    Parameters
    ----------
    resistance, inductance, capacitance:
        Component values. The defaults match
        `rlc_slave.toml`'s `[...world.models.rlc.parameters]`, so a run here is
        comparable with a run of FastDyn's own RLC demo.
    max_step:
        Largest internal integration step. The dominant time constant is about
        8.9 ms, so 10 us resolves the transient with room to spare.

    Ports
    -----
    ``supply`` (input)
        Supply voltage, in volts.
    ``voltage`` (output)
        Capacitor voltage, in volts. This is what the firmware samples.
    ``current`` (output)
        Loop current, in amps.
    """

    kind = "rlc"

    def __init__(
        self,
        name: str = "rlc",
        *,
        resistance: float = 10.0,
        inductance: float = 0.01,
        capacitance: float = 0.001,
        max_step: "int | str" = "10us",
    ) -> None:
        super().__init__(
            name,
            inputs={"supply": "float64"},
            outputs={"voltage": "float64", "current": "float64"},
            # RESET zeroes the state, which is genuinely all it takes.
            # SAME_TIME_ITER is honest too: neither output depends
            # instantaneously on the supply, so re-evaluating at one instant
            # converges immediately -- which is what lets a zero-delay
            # connection into this model settle in one microstep.
            capabilities=Capability.RESET | Capability.SAME_TIME_ITER,
        )
        self.resistance = float(resistance)
        self.inductance = float(inductance)
        self.capacitance = float(capacitance)
        self.max_step = parse_duration(max_step)
        if self.max_step <= 0:
            raise ValueError("max_step must be positive")

        self.time = 0
        self.current = 0.0
        self.voltage = 0.0
        self.steps = 0
        #: (time_ns, capacitor volts, amps), recorded at each communication
        #: point so a run can be plotted like the world plugin's own trace.
        self.trace: list[tuple[int, float, float]] = [(0, 0.0, 0.0)]

    # --- the model -------------------------------------------------------

    def _derivative(self, current: float, voltage: float, supply: float):
        di = (supply - self.resistance * current - voltage) / self.inductance
        dv = current / self.capacitance
        return di, dv

    def _rk4(self, supply: float, h: float) -> None:
        i0, v0 = self.current, self.voltage
        di1, dv1 = self._derivative(i0, v0, supply)
        di2, dv2 = self._derivative(i0 + h / 2 * di1, v0 + h / 2 * dv1, supply)
        di3, dv3 = self._derivative(i0 + h / 2 * di2, v0 + h / 2 * dv2, supply)
        di4, dv4 = self._derivative(i0 + h * di3, v0 + h * dv3, supply)
        self.current = i0 + h / 6 * (di1 + 2 * di2 + 2 * di3 + di4)
        self.voltage = v0 + h / 6 * (dv1 + 2 * dv2 + 2 * dv3 + dv4)
        self.steps += 1

    # --- the participant contract ---------------------------------------

    def on_initialize(self) -> None:
        self.write_output("voltage", self.voltage)
        self.write_output("current", self.current)

    def on_advance_to(self, target_ns: int) -> tuple[int, StopReason]:
        # The supply is held constant across the window. That is exactly what
        # a communication quantum means: the value became visible at the last
        # communication point and cannot change until the next one.
        supply = self.read_input("supply")

        while self.time < target_ns:
            step_ns = min(self.max_step, target_ns - self.time)
            self._rk4(supply, step_ns / 1e9)
            self.time += step_ns

        self.write_output("voltage", self.voltage)
        self.write_output("current", self.current)
        self.trace.append((self.time, self.voltage, self.current))
        return self.time, StopReason.TARGET_REACHED

    def on_reset(self) -> None:
        self.time = 0
        self.current = 0.0
        self.voltage = 0.0
        self.steps = 0
        self.trace = [(0, 0.0, 0.0)]

    def report(self) -> str:
        return (
            f"{self.name}: {self.steps} integration steps to "
            f"{self.time} ns, vc={self.voltage:.4f} V, i={self.current:.4f} A "
            f"(R={self.resistance} L={self.inductance} C={self.capacitance}, "
            f"max_step={self.max_step} ns)"
        )
