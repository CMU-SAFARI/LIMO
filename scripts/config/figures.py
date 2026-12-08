"""The paper's figures: what each one runs and how its results are computed and drawn.

  Figure  Simulator, cores  Workloads                    Rows
  Fig5    ChampSim, 1C      100 traces (CHAMPSIM_1C)     no_pref_lru, baseline, spsa, hillclimb, mab
  Fig6    Scarab, 1C        100 memtraces (SCARAB_1C)    default, spsa, mab, hillclimb
  Fig7    ChampSim, 4C      60 mixes (CHAMPSIM_4C)       no_pref_lru, baseline, spsa, hillclimb, mab
  Fig8    Scarab, 4C        60 mixes (SCARAB_4C)         default, spsa, mab, hillclimb
  Fig9    ChampSim, 1C      100 traces, PADC scheduler   no_pref_lru, baseline_padc, spsa, hillclimb, mab
  Fig10   Scarab, 1C        100 memtraces, PADC          default, padc, spsa, mab, hillclimb
  Fig11   ChampSim, 1C      100 traces (CHAMPSIM_1C)     no_pref_lru, baseline, LIMO at 13 settings (epoch, a, c)
  Fig12   Scarab, 1C        100 memtraces (SCARAB_1C)    default, LIMO at 13 settings (epoch, a, c)
  Fig13   ChampSim, 1C      100 traces (CHAMPSIM_1C)     no_pref_lru, baseline, LIMO tuning 2 to 12 knobs

LIMO is the spsa row; hillclimb and mab are the hill-climbing and multi-armed-bandit tuners; baseline and default
are the untuned static defaults. In Figs 11 to 13 LIMO's rows are named by their setting: spsa_e<epoch>k_a<a>_c<c>
(p for the decimal point), and spsa_d<NN> tuning NN knobs; spsa_e500k_a2_c2 and spsa_d02 are the paper's LIMO,
the spsa row of Figs 5 and 6.

rows: name -> (ChampSim executable in CHAMPSIM_BIN, or None for Scarab; options; tuner or None). A tuned row gets
--tuner-config/--tuner-log (ChampSim) or --tuner_config (Scarab) after its options.

mem: every job's memory (sbatch --mem), 1.5 times the most that any of the figure's workloads needed in the paper's
runs, rounded up.
"""
from pathlib import Path

from .simulators import CS_1C, CS_4C, NOPF_1C, NOPF_4C, PF_1C, PF_4C, SC_1C, SC_4C, SC_4C_MEM
from .tuners import KNOB_CELLS, SWEEP_CELLS

# Where limo.py writes each figure's lists, jobs, raw outputs, summaries and plots: <OUT_DIR>/<figure>/
OUT_DIR = Path(__file__).resolve().parents[2] / "results"

_CS_GROUPS = [("SPEC26", "SPEC26"), ("CVP int/fp", "CVP"), ("Google", "Google"), ("Cloud", "Cloud"), ("Graph", "Graph")]
_SC_GROUPS = [("spec17", "SPEC2017"), ("spec26", "SPEC2026"), ("memtrace", "Memtrace"), ("google", "Google")]
_TUNED_CS = [("baseline", "Static default"), ("hillclimb", "Hill climbing"), ("mab", "MAB"), ("spsa", "LIMO")]
_TUNED_SC = [("hillclimb", "Hill climbing"), ("mab", "MAB"), ("spsa", "LIMO")]


def _cs_rows(nopf, pf, base, sched, base_name="baseline"):
    opts = f"{base} --dram-scheduler {sched}"
    return {
        "no_pref_lru": (nopf, f"{base} --dram-scheduler default", None),
        base_name: (pf, opts, None),
        "spsa": (pf, opts, "spsa"),
        "hillclimb": (pf, opts, "hillclimb"),
        "mab": (pf, opts, "mab"),
    }


def _cs_cells(cells):  # Figs 11 and 13: the static rows, then LIMO at each setting
    opts = f"{CS_1C} --dram-scheduler default"
    rows = {"no_pref_lru": (NOPF_1C, opts, None), "baseline": (PF_1C, opts, None)}
    rows.update({row: (PF_1C, opts, row) for _, _, row, *_ in cells})
    return rows


def _sc_rows(base, sched, mem="", padc_row=False):
    opts = lambda s: f"{base} --ramulator_scheduling_policy {s}{' ' + mem if mem else ''}"
    rows = {"default": (None, opts("FRFCFS"), None)}
    if padc_row:
        rows["padc"] = (None, opts("PADC"), None)
    rows.update({t: (None, opts(sched), t) for t in ("spsa", "mab", "hillclimb")})
    return rows


# Figs 11 to 13 are box plots (scripts/plot_sweep_box.py): per setting, every workload's value as a box, the geomean
# as a cross. panels: (key, x-axis title, the paper's setting in bold, the x labels written where all do not fit).
_SWEEP_PANELS = [("epoch", "Epoch (K cycles)", "500", "300,500,700"), ("a", "Update gain $a$", "2", None),
                 ("c", "Perturbation $c$", "2", "1.5,2,2.5")]
_SWEEP_BOXES = [(p, x, row) for p, x, row, _ in SWEEP_CELLS]

FIGURES = {
    "Fig5": dict(
        title="1C ChampSim, default DRAM scheduler: IPC speedup over no-prefetching LRU",
        sim="champsim", cores=1, workloads="CHAMPSIM_1C", tuners="champsim", mem="8G",
        rows=_cs_rows(NOPF_1C, PF_1C, CS_1C, "default"), reference="no_pref_lru", metric="speedup",
        groups=_CS_GROUPS, totals=["Overall"],
        plot=dict(series=_TUNED_CS, ylabel="1C geomean speedup over\nno-prefetching LRU", bar_base="unity"),
    ),
    "Fig6": dict(
        title="1C Scarab, FR-FCFS scheduler: EDP normalized to the static default (lower is better)",
        sim="scarab", cores=1, workloads="SCARAB_1C", tuners="scarab", mem="7G",
        rows=_sc_rows(SC_1C, "FRFCFS"), reference="default", metric="edp",
        groups=_SC_GROUPS, totals=["Overall"],
        plot=dict(series=_TUNED_SC, reference="Static default", ylabel="1C normalized EDP\n(lower is better)",
                  bar_base="floor", xtick_size=6.4),
    ),
    "Fig7": dict(
        title="4C ChampSim, default DRAM scheduler: IPC speedup over no-prefetching LRU",
        sim="champsim", cores=4, workloads="CHAMPSIM_4C", tuners="champsim", mem="14G",
        rows=_cs_rows(NOPF_4C, PF_4C, CS_4C, "default"), reference="no_pref_lru", metric="speedup4",
        groups=[("Homogeneous", "Homogeneous"), ("Het", "Heterogeneous")], totals=["All"],
        plot=dict(series=_TUNED_CS, ylabel="4C geomean speedup over\nno-prefetching LRU", bar_base="unity",
                  groups=[("Homogeneous", "Homogeneous"), ("Het", "Heterogeneous"), ("All", "Overall")], xtick_size=7),
    ),
    "Fig8": dict(
        title="4C Scarab, FR-FCFS scheduler, until the slowest core runs 100M instructions: normalized EDP",
        sim="scarab", cores=4, workloads="SCARAB_4C", tuners="scarab", mem="11G",
        rows=_sc_rows(SC_4C, "FRFCFS", SC_4C_MEM), reference="default", metric="edp",
        groups=[("Homogeneous", "Homogeneous"), ("Het", "Heterogeneous")], totals=["All"],
        plot=dict(series=_TUNED_SC, reference="Static default", ylabel="4C normalized EDP\n(lower is better)",
                  bar_base="floor", xtick_size=7,
                  groups=[("Homogeneous", "Homogeneous"), ("Het", "Heterogeneous"), ("All", "Overall")]),
    ),
    "Fig9": dict(
        title="1C ChampSim, PADC scheduler, PADC's two knobs tuned too: IPC speedup over no-prefetching LRU",
        sim="champsim", cores=1, workloads="CHAMPSIM_1C", tuners="champsim_padc", mem="8G",
        rows=_cs_rows(NOPF_1C, PF_1C, CS_1C, "padc", base_name="baseline_padc"), reference="no_pref_lru",
        metric="speedup", groups=_CS_GROUPS, totals=["Overall"],
        plot=dict(series=[("baseline_padc", "PADC")] + _TUNED_CS[1:],
                  ylabel="1C geomean speedup over\nno-prefetching LRU", bar_base="unity"),
    ),
    "Fig10": dict(
        title="1C Scarab, PADC scheduler, PADC's two knobs tuned too: EDP normalized to static FR-FCFS",
        sim="scarab", cores=1, workloads="SCARAB_1C", tuners="scarab_padc", mem="7G",
        rows=_sc_rows(SC_1C, "PADC", padc_row=True), reference="default", metric="edp",
        groups=_SC_GROUPS, totals=["Overall"],
        plot=dict(series=[("padc", "PADC")] + _TUNED_SC,
                  ylabel="1C normalized EDP\n(lower is better)", bar_base="floor", xtick_size=6.4),
    ),
    "Fig11": dict(
        title="1C ChampSim: LIMO's sensitivity to its epoch, a and c (each varied around 500K cycles, a = 2, c = 2)",
        sim="champsim", cores=1, workloads="CHAMPSIM_1C", tuners="champsim_sweep", mem="8G",
        rows=_cs_cells(SWEEP_CELLS), reference="no_pref_lru", metric="speedup",
        groups=_CS_GROUPS, totals=["Overall"],
        boxes=dict(cells=_SWEEP_BOXES, panels=_SWEEP_PANELS, refs=[("baseline", "Static default (geomean)")],
                   ylabel="1C speedup over\nno-prefetching LRU"),
    ),
    "Fig12": dict(
        title="1C Scarab: LIMO's sensitivity to its epoch, a and c (each varied around 500K cycles, a = 2, c = 2)",
        sim="scarab", cores=1, workloads="SCARAB_1C", tuners="scarab_sweep", mem="7G",
        rows={"default": (None, f"{SC_1C} --ramulator_scheduling_policy FRFCFS", None),
              **{row: (None, f"{SC_1C} --ramulator_scheduling_policy FRFCFS", row) for _, _, row in _SWEEP_BOXES}},
        reference="default", metric="edp", groups=_SC_GROUPS, totals=["Overall"],
        boxes=dict(cells=_SWEEP_BOXES, panels=_SWEEP_PANELS, refs=[], ylabel="1C normalized EDP\n(lower is better)"),
    ),
    "Fig13": dict(
        title="1C ChampSim: LIMO as its search space grows, from its 2 knobs to 12 with Pythia's rewards",
        sim="champsim", cores=1, workloads="CHAMPSIM_1C", tuners="champsim_knobs", mem="8G",
        rows=_cs_cells(KNOB_CELLS), reference="no_pref_lru", metric="speedup",
        groups=_CS_GROUPS, totals=["Overall"],
        boxes=dict(cells=KNOB_CELLS, panels=[("d", "Tuned knobs $d$ (2 + Pythia rewards)", "2", None)],
                   refs=[("baseline", "Static default (geomean)")], ylabel="1C speedup over\nno-prefetching LRU"),
    ),
}
