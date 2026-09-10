"""Save and plot an RLC co-simulation run.

The demos print what happened; this keeps it. A run writes four kinds of file
into one directory, and the plotter reads them back — so a run can be replotted
later without re-executing QEMU, which matters when a run costs minutes.

    run.json          what was configured, and the headline numbers
    windows.csv       one row per tempo communication window
    samples.csv       what the firmware itself observed
    world_<name>.csv  the physics, as the world plugin recorded it

Plotting needs matplotlib, which is an optional extra:

    pip install -e '.[plot]'
"""

from __future__ import annotations

import csv
import json
import shutil
from pathlib import Path

# Validated categorical slots 1-3 on the light chart surface. Checked with the
# all-pairs list, because markers and lines can sit anywhere relative to each
# other: worst CVD deltaE 9.2, worst normal-vision 24.0, both clear.
#
# Slot 3 (aqua) warns on contrast against the surface at 2.74:1, which the
# relief rule covers here: every series carries a legend label and a distinct
# marker shape, so identity is never colour alone.
SERIES = ["#2a78d6", "#eb6834", "#1baf7a"]
SURFACE = "#fcfcfb"
INK = "#0b0b0b"
INK_MUTED = "#52514e"
RULE = "#dcdbd6"


def save_run(
    out_dir: "str | Path",
    meta: dict,
    windows: list[dict],
    samples: list[dict],
    traces: dict[str, Path],
) -> Path:
    """Write a run's data so it can be plotted or compared later."""
    out = Path(out_dir)
    out.mkdir(parents=True, exist_ok=True)

    (out / "run.json").write_text(json.dumps(meta, indent=2) + "\n")

    if windows:
        with (out / "windows.csv").open("w", newline="") as handle:
            writer = csv.DictWriter(handle, fieldnames=list(windows[0]))
            writer.writeheader()
            writer.writerows(windows)

    with (out / "samples.csv").open("w", newline="") as handle:
        writer = csv.DictWriter(
            handle,
            fieldnames=["instance", "index", "level", "millivolts", "from_ns", "at_ns"],
        )
        writer.writeheader()
        writer.writerows(samples)

    for name, path in traces.items():
        if not path or not Path(path).is_file():
            continue
        destination = out / f"world_{name}.csv"
        # A caller that already wrote its trace into the run directory hands
        # us the same path we would copy to; that is fine, not an error.
        if Path(path).resolve() == destination.resolve():
            continue
        shutil.copyfile(path, destination)

    return out


def _read_csv(path: Path) -> list[dict]:
    if not path.is_file():
        return []
    with path.open() as handle:
        return list(csv.DictReader(handle))


def load_run(run_dir: "str | Path") -> dict:
    """Read back what :func:`save_run` wrote."""
    run = Path(run_dir)
    meta_path = run / "run.json"
    if not meta_path.is_file():
        raise FileNotFoundError(f"no run.json in {run}; is that a run directory?")
    meta = json.loads(meta_path.read_text())

    traces = {}
    for path in sorted(run.glob("world_*.csv")):
        name = path.stem[len("world_") :]
        rows = []
        for row in _read_csv(path):
            try:
                rows.append(
                    (
                        int(row["time_ns"]),
                        float(row["rlc.output_voltage"]),
                        float(row["rlc.current"]),
                    )
                )
            except (KeyError, ValueError):
                continue
        traces[name] = rows

    return {
        "meta": meta,
        "windows": _read_csv(run / "windows.csv"),
        "samples": _read_csv(run / "samples.csv"),
        "traces": traces,
    }


def plot_run(run_dir: "str | Path", out_path: "str | Path | None" = None) -> Path:
    """Plot a saved run. Returns the image path."""
    try:
        import matplotlib
    except ImportError as exc:  # pragma: no cover - depends on the environment
        raise ImportError(
            "plotting needs matplotlib. Install the optional extra:\n"
            "    pip install -e '.[plot]'\n"
            "or plot the CSVs in run directory yourself."
        ) from exc

    matplotlib.use("Agg")
    import matplotlib.pyplot as plt

    run = Path(run_dir)
    data = load_run(run)
    meta, traces = data["meta"], data["traces"]
    if not traces:
        raise ValueError(f"no world traces in {run}; nothing to plot")

    out = Path(out_path) if out_path else run / "rlc.png"
    names = list(traces)

    fig, (ax_v, ax_i) = plt.subplots(
        2, 1, figsize=(9.5, 6.4), sharex=True, dpi=150,
        gridspec_kw={"height_ratios": [2, 1], "hspace": 0.12},
    )
    fig.patch.set_facecolor(SURFACE)

    # tempo's communication windows, behind the data: the instants at which the
    # scheduler took control and everyone had to agree on the time.
    boundaries = []
    for row in data["windows"]:
        try:
            boundaries.append(int(row["tempo_now_ns"]) / 1e6)
        except (KeyError, ValueError):
            continue
    # Past a few dozen windows the rules stop being information and become a
    # grey wash, so they are drawn only when they can still be counted.
    show_rules = 0 < len(boundaries) <= 40
    for axis in (ax_v, ax_i):
        axis.set_facecolor(SURFACE)
        if show_rules:
            for edge in boundaries:
                axis.axvline(edge, color="#c9c8c2", linewidth=0.9, zorder=1)
        axis.grid(axis="y", color=RULE, linewidth=0.6, zorder=0)
        axis.set_axisbelow(True)
        for side in ("top", "right"):
            axis.spines[side].set_visible(False)
        for side in ("left", "bottom"):
            axis.spines[side].set_color(RULE)
        axis.tick_params(colors=INK_MUTED, labelsize=9, length=3)

    # When two guests agree exactly -- which is the result worth showing -- one
    # line hides the other entirely and the figure looks like a single series.
    # So the second is drawn dashed on top: the dashes reveal the line beneath,
    # and the overlap becomes the message rather than an ambiguity.
    styles = [
        {"linewidth": 2.2, "linestyle": "-"},
        {"linewidth": 1.6, "linestyle": (0, (5, 4))},
    ]
    for index, name in enumerate(names):
        colour = SERIES[index % len(SERIES)]
        style = styles[index % len(styles)]
        rows = traces[name]
        times = [t / 1e6 for t, _v, _i in rows]
        volts = [v for _t, v, _i in rows]
        amps = [i for _t, _v, i in rows]
        label = f"guest {name}" if len(names) > 1 else "capacitor"
        ax_v.plot(times, volts, color=colour, label=label, zorder=3 + index, **style)
        ax_i.plot(times, amps, color=colour, label=label, zorder=3 + index, **style)

    # What the firmware itself saw: a handful of observations against a
    # continuous transient.
    #
    # A sample's exact instant is not reported -- only the window it was
    # printed in. But the sample value *is* the capacitor voltage at the read,
    # and the world trace records the voltage densely, so the instant can be
    # recovered: search the trace inside that window for the closest voltage.
    # Bounding the search to the window keeps it unambiguous even when the
    # transient is not monotonic.
    # Which participants sampled the circuit? Read that from the samples
    # themselves rather than from the trace names: several firmwares can share
    # one circuit, in which case the samplers are not the traces.
    samplers: list[str] = []
    for row in data["samples"]:
        who = row.get("instance")
        if who and who not in samplers:
            samplers.append(who)

    markers = ["o", "s", "D", "^"]
    for index, who in enumerate(samplers):
        if who in traces:
            rows = traces[who]
            colour = SERIES[list(traces).index(who) % len(SERIES)]
        else:
            # A sampler with no trace of its own reads the shared circuit.
            rows = next(iter(traces.values()))
            colour = SERIES[(len(traces) + index) % len(SERIES)]
        xs, ys = [], []
        for row in data["samples"]:
            if row.get("instance") != who:
                continue
            try:
                millivolts = int(row["millivolts"])
                upper = int(row["at_ns"])
                lower = int(row.get("from_ns") or 0)
            except (KeyError, ValueError, TypeError):
                continue
            volts = millivolts / 1000.0
            candidates = [(t, v) for t, v, _i in rows if lower <= t <= upper]
            if candidates:
                when = min(candidates, key=lambda item: abs(item[1] - volts))[0]
            else:
                when = upper
            xs.append(when / 1e6)
            ys.append(volts)
        if xs:
            label = (
                "firmware sample" if len(samplers) == 1
                else f"{who} read"
            )
            ax_v.scatter(
                xs, ys, s=54, marker=markers[index % len(markers)],
                facecolors="none", edgecolors=colour,
                linewidths=1.5, zorder=6, label=label,
            )

    guard_ns = meta.get("guard_ns")
    quantum_ns = meta.get("quantum_ns")
    title = "RLC circuit under tempo's clock"
    if meta.get("shared_circuit"):
        title = "Two firmwares interacting through one tempo-owned circuit"
    elif meta.get("owner_of_physics") == "tempo":
        title = "RLC circuit owned by tempo: clock, model and coupling"
    elif len(names) > 1:
        title = f"{len(names)} RLC guests on one tempo clock"
    ax_v.set_title(title, color=INK, fontsize=13, pad=26, loc="left")

    subtitle_bits = []
    if quantum_ns:
        subtitle_bits.append(f"quantum {quantum_ns / 1e6:g} ms")
    if meta.get("exact"):
        subtitle_bits.append("exact stops, no guard band")
    elif guard_ns:
        subtitle_bits.append(f"guard {guard_ns / 1e6:g} ms")
    if meta.get("worst_skew_ns") is not None:
        subtitle_bits.append(f"worst skew {meta['worst_skew_ns']} ns")
    if meta.get("worst_voltage_difference") is not None:
        subtitle_bits.append(f"worst ΔV {meta['worst_voltage_difference']:.1e} V")
    if subtitle_bits:
        ax_v.annotate(
            "  ·  ".join(subtitle_bits),
            xy=(0, 1.008), xycoords="axes fraction",
            color=INK_MUTED, fontsize=9, va="bottom",
        )

    ax_v.set_ylabel("capacitor (V)", color=INK_MUTED, fontsize=10)
    ax_i.set_ylabel("current (A)", color=INK_MUTED, fontsize=10)
    ax_i.set_xlabel(
        "logical time (ms) — vertical rules are tempo's communication windows"
        if show_rules
        else f"logical time (ms) — {len(boundaries)} communication windows, "
             "too many to draw",
        color=INK_MUTED, fontsize=10,
    )

    # The world plugin advances physics *on access*, so the circuit's record
    # stops at the last time the firmware read it -- which can be well before
    # logical time ended. Without saying so, the curve just stops and looks
    # truncated.
    reached = meta.get("logical_time_reached_ns")
    last_physics = max((rows[-1][0] for rows in traces.values() if rows), default=0)
    if reached and last_physics and reached > last_physics * 1.02:
        ax_v.axvline(last_physics / 1e6, color=INK_MUTED, linewidth=0.9,
                     linestyle=(0, (2, 3)), zorder=2)
        ax_v.annotate(
            "physics last advanced here\n(the world advances on access)",
            xy=(last_physics / 1e6, ax_v.get_ylim()[0]),
            xytext=(-8, 14), textcoords="offset points",
            color=INK_MUTED, fontsize=8.5, va="bottom", ha="right", zorder=7,
        )
        for axis in (ax_v, ax_i):
            axis.set_xlim(right=reached / 1e6)

    handles, labels = ax_v.get_legend_handles_labels()
    if len(labels) > 1:
        legend = ax_v.legend(
            handles, labels, loc="upper left", frameon=False,
            fontsize=9, labelcolor=INK_MUTED, handlelength=2.6,
        )
        legend.set_zorder(6)

    fig.savefig(out, facecolor=SURFACE, bbox_inches="tight")
    plt.close(fig)
    return out


def main(argv: "list[str] | None" = None) -> int:
    import argparse

    parser = argparse.ArgumentParser(
        description="Plot a saved RLC co-simulation run."
    )
    parser.add_argument("run_dir", help="directory written by a demo's --save")
    parser.add_argument("-o", "--output", help="image path (default: <run_dir>/rlc.png)")
    args = parser.parse_args(argv)

    try:
        path = plot_run(args.run_dir, args.output)
    except (ImportError, ValueError, FileNotFoundError) as error:
        print(f"error: {error}", file=__import__("sys").stderr)
        return 1
    print(f"wrote {path}")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
