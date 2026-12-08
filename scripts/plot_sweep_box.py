#!/usr/bin/env python3
import argparse
import csv
import math
import os
from collections import defaultdict

import matplotlib

matplotlib.use("Agg")
import matplotlib.patheffects as pe  # noqa: E402
import matplotlib.pyplot as plt  # noqa: E402
from matplotlib.cbook import boxplot_stats  # noqa: E402
from matplotlib.lines import Line2D  # noqa: E402

LIMO = "#1F77B4"   # LIMO's color in the controller figures
INK = "#333333"
HALO = [pe.withStroke(linewidth=1.8, foreground="white")]  # keeps the cross legible on the box
# Reference lines wear their controller's color from the controller figures; anything else is gray.
REF_COLORS = {"static default": "#666666", "hill climbing": "#E69F00", "mab": "#009E73"}


def gmean(vals):
    return math.exp(sum(math.log(v) for v in vals) / len(vals))


def box_stats(vals):
    """Tukey box statistics (whiskers at 1.5 x IQR) on log(value), mapped back."""
    st = boxplot_stats([math.log(v) for v in vals], whis=1.5)[0]
    for k in ("mean", "med", "q1", "q3", "whislo", "whishi", "cilo", "cihi"):
        st[k] = math.exp(st[k])
    st["fliers"] = [math.exp(v) for v in st["fliers"]]
    return st


def pairs(items, what):
    out = []
    for item in items or []:
        key, sep, value = item.partition("=")
        if not key or not sep:
            raise SystemExit(f"--{what} {item!r}: expected KEY=VALUE")
        out.append((key, value))
    return out


def main():
    p = argparse.ArgumentParser(description="Box-and-whisker figure of a parameter sweep (Figs 11 to 13).")
    p.add_argument("--csv", required=True, help="per-trace CSV (Panel,X,Trace,Value) or per-box CSV (this script's)")
    p.add_argument("--out", required=True, help="figure path (.pdf); .png and .csv are written alongside")
    p.add_argument("--panel", action="append", metavar="PANEL=TITLE",
                   help="x-axis title of a panel (repeat, in order); panels not named are not drawn")
    p.add_argument("--bold", action="append", metavar="PANEL=X", help="bold this x tick label (the paper's setting)")
    p.add_argument("--ref", action="append", metavar="ROW=LABEL", help="dashed line at a reference row's geomean")
    p.add_argument("--label", action="append", metavar="PANEL=X,X,...",
                   help="write only these x tick labels in PANEL, where all do not fit (each box marks its x)")
    p.add_argument("--ylabel", default="1C speedup over\\nno-prefetching LRU", help=r"y label (\n breaks the line)")
    p.add_argument("--width", type=float, default=3.4)
    p.add_argument("--height", type=float, default=1.9)
    p.add_argument("--xtick-size", type=float, default=7.0)
    args = p.parse_args()

    # data: panel -> x -> box statistics (n, mean = the geomean, med, q1, q3, whislo, whishi); "ref" holds n and mean
    data = defaultdict(dict)
    with open(args.csv) as f:
        rows = list(csv.DictReader(f))
    if rows and "Trace" in rows[0]:
        values = defaultdict(dict)
        for r in rows:
            values[r["Panel"]].setdefault(r["X"], []).append(float(r["Value"]))
        for panel, xs in values.items():
            for x, v in xs.items():
                st = {"n": len(v), "mean": gmean(v)}
                if panel != "ref":
                    st.update({k: b for k, b in box_stats(v).items() if k in ("med", "q1", "q3", "whislo", "whishi")})
                data[panel][x] = st
    else:
        cols = {"med": "Median", "q1": "Q1", "q3": "Q3", "whislo": "WhiskerLow", "whishi": "WhiskerHigh"}
        for r in rows:
            st = {"n": int(r["N"]), "mean": float(r["Geomean"])}
            if r["Panel"] != "ref":
                st.update({k: float(r[c]) for k, c in cols.items()})
            data[r["Panel"]][r["X"]] = st
    panels = pairs(args.panel, "panel") or [(k, k) for k in data if k != "ref"]
    missing = [k for k, _ in panels if k not in data]
    if missing:
        raise SystemExit(f"{args.csv}: no panel(s) {', '.join(missing)}; it has {', '.join(data)}")
    bold = dict(pairs(args.bold, "bold"))
    shown = {k: v.split(",") for k, v in pairs(args.label, "label")}
    refs = []
    for row, label in pairs(args.ref, "ref"):
        if row not in data.get("ref", {}):
            raise SystemExit(f"{args.csv}: no reference row {row!r}")
        color = next((c for k, c in REF_COLORS.items() if label.lower().startswith(k)), "#666666")
        refs.append((row, label, data["ref"][row]["mean"], color))
    counts = {b["n"] for k, _ in panels for b in data[k].values()} | {b["n"] for b in data.get("ref", {}).values()}
    if len(counts) != 1:
        print(f"warning: the boxes have different trace counts {sorted(counts)}")

    plt.rcParams.update({
        "font.family": "serif",
        "font.size": 8,
        "mathtext.fontset": "dejavuserif",
        "axes.labelsize": 8,
        "xtick.labelsize": args.xtick_size,
        "ytick.labelsize": 7.5,
    })
    fig, axes = plt.subplots(1, len(panels), figsize=(args.width, args.height), sharey=True, squeeze=False)
    axes = axes[0]
    left, right = 0.58 / args.width, 1 - 0.034 / args.width
    fig.subplots_adjust(left=left, right=right, bottom=0.4 / args.height, top=1 - 0.23 / args.height, wspace=0.07)

    base, _ = os.path.splitext(args.out)
    os.makedirs(os.path.dirname(os.path.abspath(args.out)), exist_ok=True)
    table = csv.writer(open(base + ".csv", "w", newline=""), lineterminator="\n")
    table.writerow(["Panel", "X", "N", "Geomean", "Median", "Q1", "Q3", "WhiskerLow", "WhiskerHigh"])
    for row, _, value, _ in refs:
        table.writerow(["ref", row, data["ref"][row]["n"], f"{value:.4f}", "", "", "", "", ""])

    drawn = [1.0] + [v for _, _, v, _ in refs]
    for ax, (panel, title) in zip(axes, panels):
        xs_labels = list(data[panel])
        stats = [data[panel][x] for x in xs_labels]
        xs = list(range(len(xs_labels)))
        bp = ax.bxp(stats, positions=xs, widths=0.6, patch_artist=True, showfliers=False, manage_ticks=False,
                    boxprops=dict(facecolor=LIMO, edgecolor=INK, lw=0.5),
                    medianprops=dict(color="black", lw=0.9),
                    whiskerprops=dict(color=INK, lw=0.5), capprops=dict(color=INK, lw=0.5))
        means = [st["mean"] for st in stats]
        ax.scatter(xs, means, marker="x", s=10, zorder=4, color="black", linewidths=0.8, path_effects=HALO)
        drawn += means + [y for ln in bp["whiskers"] for y in ln.get_ydata()]
        for x, st in zip(xs_labels, stats):
            table.writerow([panel, x, st["n"], *(f"{st[k]:.4f}" for k in ("mean", "med", "q1", "q3", "whislo", "whishi"))])

        ax.axhline(1.0, color="black", lw=0.8, zorder=1)
        for _, _, value, color in refs:
            ax.axhline(value, color=color, lw=0.8, ls=(0, (3, 2)), zorder=1)
        for opt, xs_given in (("bold", [bold.get(panel)]), ("label", shown.get(panel, []))):
            bad = [x for x in xs_given if x is not None and x not in xs_labels]
            if bad:
                raise SystemExit(f"--{opt} {panel}={','.join(bad)}: no such x; the panel has {', '.join(xs_labels)}")
        ax.set_xticks(xs)
        ax.set_xticklabels([x if panel not in shown or x in shown[panel] else "" for x in xs_labels])
        if panel in bold:
            ax.get_xticklabels()[xs_labels.index(bold[panel])].set_fontweight("bold")
        ax.tick_params(axis="x", length=0)
        ax.set_xlim(-0.6, len(xs) - 0.4)
        ax.set_xlabel(title)
        ax.grid(True, axis="y", lw=0.3, alpha=0.4)
        ax.set_axisbelow(True)

    fig.align_xlabels(axes)
    lo, hi = min(drawn), max(drawn)
    pad = 0.04 * (hi - lo)
    axes[0].set_ylim(lo - pad, hi + pad)
    axes[0].set_ylabel(args.ylabel.replace("\\n", "\n"))
    # Widen the left margin if the y tick labels push the y label off the figure.
    fig.canvas.draw()
    x0 = axes[0].get_tightbbox(fig.canvas.get_renderer()).x0
    if x0 < 2:
        left += (2 - x0) / fig.dpi / args.width
        fig.subplots_adjust(left=left)

    marks = [Line2D([], [], color="black", lw=0.9, label="median"),
             Line2D([], [], ls="none", marker="x", markersize=3.2, color="black", markeredgewidth=0.8,
                    path_effects=HALO, label="geomean")]
    marks += [Line2D([], [], color=color, lw=0.8, ls=(0, (3, 2)), label=label) for _, label, _, color in refs]
    fig.legend(handles=marks, loc="upper center", bbox_to_anchor=((left + right) / 2, 1.0), ncol=len(marks),
               frameon=False, fontsize=6.6, columnspacing=0.9, handlelength=1.6, handletextpad=0.4, borderpad=0.0)

    fig.savefig(args.out)
    fig.savefig(base + ".png", dpi=200)
    print(f"wrote {args.out}, {base}.png and {base}.csv")


if __name__ == "__main__":
    main()
