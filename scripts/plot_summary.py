#!/usr/bin/env python3

import argparse
import csv
import os
import sys

import matplotlib

matplotlib.use("Agg")
import matplotlib.patheffects as pe
import matplotlib.pyplot as plt
import matplotlib.ticker as mticker

# Okabe-Ito derived; fixed order, never cycled (the paper's figures).
PALETTE = ["#888888", "#E69F00", "#009E73", "#1F77B4",
           "#D55E00", "#CC79A7", "#56B4E9", "#F0E442"]
CONTROLLER_COLORS = {"static default": "#888888", "hill climbing": "#E69F00",
                     "mab": "#009E73", "limo": "#1F77B4"}
FMT = "{:.3f}"


def pairs(items, what):
    """KEY=LABEL arguments as (key, label); a bare KEY keeps its name."""
    out = []
    for item in items or []:
        key, _, value = item.partition("=")
        if not key:
            raise SystemExit(f"--{what} {item!r}: expected KEY or KEY=LABEL")
        out.append((key, value or key))
    return out


def series_colors(labels, override):
    if override:
        colors = override.split(",")
        if len(colors) < len(labels):
            raise SystemExit(f"--colors: {len(colors)} colors for {len(labels)} series")
        return colors[:len(labels)]
    # Other series take the palette's non-controller colors first, so they never
    # wear a controller's color while there is another one left.
    fixed = [CONTROLLER_COLORS.get(lab.lower()) for lab in labels]
    reserved = set(CONTROLLER_COLORS.values())
    spare = iter([c for c in PALETTE if c not in reserved] + [c for c in PALETTE if c in reserved and c not in fixed])
    return [c or next(spare) for c in fixed]


def read_summary(path, series, groups, only_listed=False):
    with open(path) as f:
        rows = list(csv.DictReader(f))
    if not rows:
        raise SystemExit(f"{path}: no data rows")
    cols = rows[0].keys()
    n_col = next((c for c in ("Traces", "N") if c in cols), None)
    missing = [c for c, _ in series if c not in cols] + ([] if n_col and "Group" in cols else ["Group/Traces"])
    if missing:
        raise SystemExit(f"{path}: no column(s) {', '.join(missing)}; it has {', '.join(cols)}")
    by_group = {r["Group"]: r for r in rows}
    unknown = [g for g, _ in groups if g not in by_group]
    if unknown:
        raise SystemExit(f"{path}: no group(s) {', '.join(unknown)}; it has {', '.join(by_group)}")
    # Listed groups first, in the order given; any others after them, sorted, and
    # Overall last.
    label = dict(groups)
    order = [g for g, _ in groups]
    if not only_listed:
        order += sorted(g for g in by_group if g not in label and g != "Overall")
        if "Overall" in by_group and "Overall" not in label:
            order.append("Overall")
    return [(label.get(g, g), by_group[g][n_col], [float(by_group[g][c]) for c, _ in series]) for g in order]


def main():
    p = argparse.ArgumentParser(description="Grouped-bar figure of a per-group summary CSV (Figs 5 to 10).")
    p.add_argument("--csv", required=True, help="summary CSV (Group, Traces, one column per configuration)")
    p.add_argument("--out", required=True, help="figure path (.pdf); .png and .csv are written alongside")
    p.add_argument("--series", action="append", required=True, metavar="COLUMN[=LABEL]",
                   help="a bar series: summary column and legend label (repeat, in legend order)")
    p.add_argument("--reference", metavar="LABEL", default=None,
                   help="also draw the reference the values are normalized to, as a first series at 1.0 in every "
                        "group (e.g. Scarab's static default)")
    p.add_argument("--group", action="append", metavar="VALUE[=LABEL]",
                   help="rename a group and fix its place on the x axis (repeat, in order); "
                        "groups not named follow, sorted, with Overall last")
    p.add_argument("--only-listed", action="store_true", help="plot only the groups named by --group")
    p.add_argument("--config", default="1C", help="tag for the figure CSV and the default y label")
    p.add_argument("--ylabel", default=None, help=r"y label (\n breaks the line); default: "
                   "'<config> geomean speedup over\\nno-prefetching LRU'")
    p.add_argument("--width", type=float, default=3.4)
    p.add_argument("--height", type=float, default=1.6)
    p.add_argument("--ylim", nargs=2, type=float, default=None,
                   help="y-axis limits (default: fitted to the data)")
    p.add_argument("--no-values", action="store_true", help="omit the per-bar value labels")
    p.add_argument("--value-size", type=float, default=5.4, help="font size of the per-bar value labels")
    p.add_argument("--xtick-size", type=float, default=None,
                   help="x tick label size (default: shrunk to fit the longest label in a group's slot)")
    p.add_argument("--xtick-rot", type=float, default=0.0, help="rotate the x tick labels by this many degrees")
    p.add_argument("--ytick-step", type=float, default=None,
                   help="y ticks every this many units (default: matplotlib's locator)")
    p.add_argument("--bar-base", choices=("unity", "floor"), default="unity",
                   help="bars grow from 1.0 (unity) or from a floor fitted to the data (floor)")
    p.add_argument("--colors", default=None, help="comma-separated colors, in series order")
    p.add_argument("--legend-cols", type=int, default=None,
                   help="legend entries per row (default: all in one row, as in the paper)")
    args = p.parse_args()

    series = pairs(args.series, "series")
    labels = [lab for _, lab in series]
    if args.only_listed and not args.group:
        raise SystemExit("--only-listed needs at least one --group")
    data = read_summary(args.csv, series, pairs(args.group, "group"), args.only_listed)
    if args.reference:
        labels = [args.reference] + labels
        data = [(g, n, [1.0] + v) for g, n, v in data]
    groups = [g for g, _, _ in data]
    vals = {lab: [v[j] for _, _, v in data] for j, lab in enumerate(labels)}
    colors = series_colors(labels, args.colors)

    base, _ = os.path.splitext(args.out)
    os.makedirs(os.path.dirname(os.path.abspath(args.out)), exist_ok=True)
    with open(base + ".csv", "w", newline="") as f:
        w = csv.writer(f)
        w.writerow(["Config", "Group", "N", *labels])
        for g, n, v in data:
            w.writerow([args.config, g, n, *(FMT.format(x) for x in v)])

    plt.rcParams.update({
        "font.family": "serif",
        "font.size": 8,
        "axes.labelsize": 8,
        "legend.fontsize": 7,
        "xtick.labelsize": 8,
        "ytick.labelsize": 7.5,
    })

    fig, ax = plt.subplots(figsize=(args.width, args.height), constrained_layout=True)
    n = len(labels)
    w = 0.76 / n                              # groups occupy ~76% of their slot
    floor = args.bar_base == "floor"
    lo = min(min(v) for v in vals.values())
    hi = max(max(v) for v in vals.values())
    # The label offset is in data units, and the two geometries span very different
    # ranges, so scale it.
    pad = 0.02 * max(max(hi, 1.0) - lo, 0.01)
    for j, lab in enumerate(labels):
        xs = [i + (j - (n - 1) / 2) * (w + 0.015) for i in range(len(groups))]
        if floor:
            ax.bar(xs, vals[lab], width=w, color=colors[j], label=lab)
        else:
            ax.bar(xs, [v - 1.0 for v in vals[lab]], width=w, bottom=1.0, color=colors[j], label=lab)
        if args.no_values:
            continue
        for x, v in zip(xs, vals[lab]):
            if floor:
                # Above the bar top; the white halo lets a label cross a gridline.
                ax.text(x, v + pad, FMT.format(v), ha="center", va="bottom",
                        fontsize=args.value_size, rotation=90, color="#333333", zorder=4,
                        path_effects=[pe.withStroke(linewidth=1.4, foreground="white")])
            else:
                # A bar below 1.0 grows downward, so its label hangs under the bar end.
                up = v >= 1.0
                ax.text(x, v + (pad if up else -pad), FMT.format(v),
                        ha="center", va="bottom" if up else "top",
                        fontsize=args.value_size, rotation=90, color="#333333")

    if args.ylim:
        ax.set_ylim(*args.ylim)
    elif floor:
        # Fit the floor to the data, keeping 1.0 in view; only the top needs room
        # for the rotated labels.
        top = max(hi, 1.0)
        span = (top - lo) or 0.01
        room = 0.34 if not args.no_values else 0.06
        ax.set_ylim(lo - 0.16 * span, top + room * span)
    else:
        # Bars grow from 1.0, so 1.0 is always in view and each end is padded only
        # if bars reach it.
        lo, hi = min(lo, 1.0), max(hi, 1.0)
        span = (hi - lo) or 0.01
        room = 0.30 if not args.no_values else 0.08
        ax.set_ylim(lo - (room if lo < 1.0 else 0.03) * span, hi + (room if hi > 1.0 else 0.03) * span)
    if args.ytick_step:
        ax.yaxis.set_major_locator(mticker.MultipleLocator(args.ytick_step))
    ax.set_xticks(range(len(groups)))
    if args.xtick_size:
        xt = args.xtick_size
    else:
        # fit the longest label into one group's slot (~0.5 * fontsize per char)
        slot_pt = 0.9 * (args.width * 0.82 / len(groups)) * 72.0
        xt = min(8.0, max(5.0, slot_pt / (0.5 * max(len(g) for g in groups))))
    ax.set_xticklabels(groups, fontsize=xt, rotation=args.xtick_rot,
                       ha="center" if not args.xtick_rot else "right")
    ylabel = args.ylabel.replace("\\n", "\n") if args.ylabel else f"{args.config} geomean speedup over\nno-prefetching LRU"
    ax.set_ylabel(ylabel)
    if not floor:
        ax.axhline(1.0, color="black", lw=0.8)
    ax.grid(True, axis="y", lw=0.3, alpha=0.4)
    ax.set_axisbelow(True)
    legend = ax.legend(loc="lower left", bbox_to_anchor=(-0.02, 1.0), ncol=args.legend_cols or n,
                       frameon=False, fontsize=6.6, columnspacing=0.9, handlelength=1.0,
                       handletextpad=0.4, borderpad=0.0)

    # constrained_layout narrows the axes to make room for a legend wider than
    # them, which wrecks the figure rather than failing; say so.
    fig.canvas.draw()
    if (legend.get_window_extent().x1 > fig.bbox.x1 + 1
            or ax.get_window_extent().width < 0.5 * fig.bbox.width):
        print(f"warning: the legend does not fit in {args.width} in; shorten the labels, "
              "pass --legend-cols or a larger --width", file=sys.stderr)

    fig.savefig(args.out)
    fig.savefig(base + ".png", dpi=200)
    print(f"wrote {args.out}, {base}.png and {base}.csv")


if __name__ == "__main__":
    main()
