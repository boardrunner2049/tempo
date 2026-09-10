"""The FastDyn slave adapter, driven against a fake QMP budget server.

These run without a FastDyn build, and they exercise the cases that are
awkward to produce on demand with a real guest: an overshoot larger than the
guard band, the firmware finishing mid-slice, and a guest that was already
running before the master connected.
"""

from __future__ import annotations

import sys
from pathlib import Path

import pytest

_EXAMPLES = Path(__file__).resolve().parent.parent / "examples" / "fastdyn"
sys.path.insert(0, str(_EXAMPLES))

import tempo  # noqa: E402
from tempo import Mock, Simulation, StopReason  # noqa: E402

fake_slave = pytest.importorskip("fake_slave")
fastdyn_slave = pytest.importorskip("fastdyn_slave")

FakeSlave = fake_slave.FakeSlave
FastDynSlave = fastdyn_slave.FastDynSlave

# The adapter reuses FastDyn's own master client rather than reimplementing
# QMP. Without a FastDyn checkout there is nothing to test here.
try:
    fastdyn_slave.load_budget_master()
except ImportError as exc:  # pragma: no cover - depends on the machine
    pytest.skip(f"FastDyn not available: {exc}", allow_module_level=True)


@pytest.fixture
def socket_path(tmp_path):
    return str(tmp_path / "fake.qmp")


def federation(socket_path, *, end="100ms", quantum="20ms", guard="1ms"):
    sim = Simulation(end_time=end, quantum=quantum, trace=True)
    firmware = sim.add(FastDynSlave("firmware", socket_path, guard=guard))
    monitor = sim.add(
        Mock(
            "monitor",
            echo=True,
            inputs={"guest_time": "int64", "overshoot": "int64"},
            outputs={"seen_time": "int64", "seen_overshoot": "int64"},
        )
    )
    sim.connect(firmware["guest_time"], monitor["guest_time"])
    sim.connect(firmware["overshoot"], monitor["overshoot"])
    return sim, firmware, monitor


def test_tempo_owns_the_guest_clock(socket_path):
    with FakeSlave(socket_path) as fake:
        sim, firmware, _ = federation(socket_path)
        with sim:
            sim.run()

            assert sim.finished
            assert sim.now == tempo.parse_duration("100ms")
            # The guest executed only what it was granted, and only that.
            assert firmware.slices > 0
            assert fake.slices == firmware.slices
            # The guest ran everything it was granted, and no more than that
            # plus its worst overshoot. Nothing executed unbidden.
            assert firmware.granted_ns <= firmware.guest_time
            assert firmware.guest_time <= firmware.granted_ns + firmware.overshoot_max
            # It ends within one guard band of the federation's end time.
            assert firmware.guest_time <= sim.now
            assert firmware.guest_time >= sim.now - firmware.guard


def test_values_reach_another_participant(socket_path):
    with FakeSlave(socket_path):
        sim, firmware, _ = federation(socket_path)
        with sim:
            sim.run()
            # Real measurements from the slave crossed a compiled port.
            seen = sim.value("monitor.seen_time")
            assert seen > 0
            assert seen <= firmware.guest_time


def test_the_guard_band_keeps_the_guest_inside_its_horizon(socket_path):
    """The whole point of the guard: never past what tempo granted."""
    with FakeSlave(socket_path):
        sim, firmware, _ = federation(socket_path)
        with sim:
            sim.run()
            # The adapter raises if the guest ever passes a target, so a clean
            # run is the assertion. Confirm it really did overshoot its own
            # deadlines, or the test proves nothing.
            assert firmware.overshoot_max > 0
            assert firmware.overshoot_max < firmware.guard


def test_an_overshoot_larger_than_the_guard_is_reported(socket_path):
    """Absorbing this silently would mean the guest computed past a promise."""
    with FakeSlave(socket_path, overshoots=(3_000_000,)):
        sim, _, _ = federation(socket_path, guard="1ms")
        with sim, pytest.raises(RuntimeError, match="overshooting the"):
            sim.run()


def test_a_firmware_that_finishes_ends_its_participation(socket_path):
    with FakeSlave(socket_path, overshoots=(0,), shutdown_at_ns=50_000_000):
        sim, firmware, _ = federation(socket_path)
        with sim:
            sim.run()
            # The firmware's participation ended when the guest shut down.
            assert firmware.finished
            # The guest vanished mid-slice, so the master never learned where
            # it got to. The adapter keeps the last time it could confirm
            # rather than guessing -- which is why this is below the shutdown
            # point, not at it.
            assert 0 < firmware.guest_time <= 50_000_000
            # The monitor is still live, so the federation still runs to its
            # configured end: one participant finishing is not the end of the
            # world, only of that participant.
            assert sim.finished
            assert sim.now == tempo.parse_duration("100ms")


def test_a_guest_that_is_already_running_is_refused(socket_path):
    """A boot prefix outside the co-simulation silently offsets every clock."""
    with FakeSlave(socket_path, start_time_ns=480):
        sim, _, _ = federation(socket_path)
        with sim, pytest.raises(RuntimeError, match="stop_on_start"):
            sim.run()


def test_reset_is_refused_because_the_budget_cannot_rewind(socket_path):
    with FakeSlave(socket_path):
        sim, _, _ = federation(socket_path)
        with sim:
            sim.run("40ms")
            with pytest.raises(tempo.TempoError, match="cannot be reset"):
                sim.reset()


def test_a_zero_guard_is_refused(socket_path):
    with pytest.raises(ValueError, match="guard must be greater than zero"):
        FastDynSlave("firmware", socket_path, guard=0)


def test_the_trace_records_both_participants_on_one_clock(socket_path):
    with FakeSlave(socket_path):
        sim, _, _ = federation(socket_path)
        with sim:
            sim.run()
            assert len(sim.trace) > 0
            # One trace, both participants, one logical clock.
            participants = {e.participant for e in sim.trace if e.participant < 2}
            assert participants == {0, 1}
            assert all(e.time <= tempo.parse_duration("100ms") for e in sim.trace)
