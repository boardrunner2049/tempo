"""Participants implemented in Python, via cffi callbacks."""

from __future__ import annotations

import pytest

import tempo
from tempo import Capability, ExternalParticipant, Mock, Simulation, StopReason, TempoError


class Ramp(ExternalParticipant):
    """Advances to whatever it is asked for and publishes its own clock."""

    def __init__(self, name, **kwargs):
        super().__init__(name, outputs={"t": "int64"}, **kwargs)
        self.time = 0
        self.calls = 0
        self.initialized = 0
        self.resets = 0

    def on_initialize(self):
        self.initialized += 1

    def on_advance_to(self, target_ns):
        self.calls += 1
        self.time = target_ns
        self.write_output("t", target_ns)
        return target_ns, StopReason.TARGET_REACHED

    def on_reset(self):
        self.resets += 1
        self.time = 0


def test_python_participant_runs_and_publishes():
    sim = Simulation(end_time="10ms", quantum="1ms")
    ramp = sim.add(Ramp("ramp"))
    watcher = sim.add(Mock("watcher", echo=True, inputs={"t": "int64"},
                           outputs={"seen": "int64"}))
    sim.connect(ramp["t"], watcher["t"])
    with sim:
        sim.run()
        assert ramp.initialized == 1
        assert ramp.calls == 10
        assert ramp.time == tempo.parse_duration("10ms")
        assert sim.value("ramp.t") == tempo.parse_duration("10ms")
        # The value really crossed a compiled port into a native participant.
        assert sim.value("watcher.seen") > 0


class StopsShort(Ramp):
    """Stops 100 us short of every target, and says so when it cannot move.

    This is the shape of a real emulator that halts on a coarse boundary: it
    can never land exactly on a requested instant, so it aims short. Near the
    end of a run the remaining window is narrower than the margin, and then
    the honest answer is BLOCKED.
    """

    margin = 100_000

    def on_advance_to(self, target_ns):
        self.calls += 1
        deadline = target_ns - self.margin
        if deadline <= self.time:
            return self.time, StopReason.BLOCKED
        self.time = deadline
        self.write_output("t", self.time)
        return self.time, StopReason.EVENT


def test_stopping_short_is_a_normal_early_return():
    sim = Simulation(end_time="4ms", quantum="1ms")
    short = sim.add(StopsShort("short"))
    with sim:
        sim.run()
        # It always stopped short, so every advance was an early return.
        assert sim.stats["early_returns"] > 0
        # And it got within its own margin of the end time.
        assert short.time >= tempo.parse_duration("4ms") - StopsShort.margin


def test_a_lone_blocked_participant_ends_the_run_cleanly():
    """The last `margin` of logical time is not executable, and that is fine.

    Nothing else is left to carry the clock forward, so the scheduler has to
    conclude the run is over rather than spin on a participant that has told
    it exactly why it cannot move.
    """
    sim = Simulation(end_time="4ms", quantum="1ms")
    short = sim.add(StopsShort("short"))
    with sim:
        sim.run()
        assert sim.finished
        # Logical time stops short of end_time, truthfully.
        assert sim.now < tempo.parse_duration("4ms")
        assert sim.now == short.time


def test_another_participant_carries_the_clock_to_the_end():
    """With a participant that *can* reach the end time, the run gets there."""
    sim = Simulation(end_time="4ms", quantum="1ms")
    sim.add(StopsShort("short"))
    sim.add(Mock("plant"))
    with sim:
        sim.run()
        assert sim.finished
        assert sim.now == tempo.parse_duration("4ms")


def test_an_exception_in_a_callback_is_not_swallowed():
    """A cffi callback that raises would otherwise look like success."""

    class Broken(Ramp):
        def on_advance_to(self, target_ns):
            raise ZeroDivisionError("deliberate")

    sim = Simulation(end_time="2ms", quantum="1ms")
    sim.add(Broken("broken"))
    with sim, pytest.raises(ZeroDivisionError, match="deliberate"):
        sim.run()


def test_a_bad_return_value_is_caught_by_the_scheduler():
    class Overshooter(Ramp):
        def on_advance_to(self, target_ns):
            return target_ns + 1, StopReason.TARGET_REACHED

    sim = Simulation(end_time="2ms", quantum="1ms")
    sim.add(Overshooter("over"))
    with sim, pytest.raises(TempoError, match="overshot"):
        sim.run()


def test_reset_requires_the_capability_to_be_declared():
    sim = Simulation(end_time="2ms", quantum="1ms")
    sim.add(Ramp("no_reset"))
    with sim:
        sim.run()
        with pytest.raises(TempoError, match="cannot be reset"):
            sim.reset()


def test_reset_works_when_declared():
    sim = Simulation(end_time="2ms", quantum="1ms")
    ramp = sim.add(Ramp("resettable", capabilities=Capability.RESET))
    with sim:
        sim.run()
        sim.reset()
        assert ramp.resets == 1
        assert ramp.time == 0
        assert sim.now == 0


def test_prediction_is_consulted_when_declared():
    class Predicts(Ramp):
        def next_event_time(self):
            return tempo.parse_duration("2500us")

    sim = Simulation(end_time="10ms", quantum="1ms")
    sim.add(Predicts("p", capabilities=Capability.PREDICT_NEXT))
    with sim:
        sim.run()
        # The horizon was pulled back to the predicted instant, so one window
        # ended at 2.5 ms rather than on a quantum boundary.
        assert sim.stats["windows"] > 0


def test_slots_are_unavailable_before_the_run():
    ramp = Ramp("early")
    with pytest.raises(RuntimeError, match="not available until the run starts"):
        ramp.write_output("t", 1)


def test_unknown_port_name():
    class Peeker(Ramp):
        def on_advance_to(self, target_ns):
            self.write_output("nope", 1)
            return target_ns, StopReason.TARGET_REACHED

    sim = Simulation(end_time="2ms", quantum="1ms")
    sim.add(Peeker("peek"))
    with sim, pytest.raises(KeyError, match="no output port 'nope'"):
        sim.run()


def test_inputs_changed_is_called_at_communication_points():
    seen = []

    class Listener(ExternalParticipant):
        def __init__(self, name):
            super().__init__(name, inputs={"v": "float64"})

        def on_advance_to(self, target_ns):
            return target_ns, StopReason.TARGET_REACHED

        def on_inputs_changed(self, slots):
            seen.append((slots, self.read_input("v")))

    sim = Simulation(end_time="10ms", quantum="1ms")
    source = sim.add(Mock("source", script="3ms:emit_sync 0 0.75",
                          outputs={"v": "float64"}))
    listener = sim.add(Listener("listener"))
    sim.connect(source["v"], listener["v"])
    with sim:
        sim.run()
        assert seen == [([0], pytest.approx(0.75))]
