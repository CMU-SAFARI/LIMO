"""The online tuners, written to results/<figure>/tuners/<row>.json for each tuned row. Each tunes its params'
value lists online, one step every epoch_cycles LLC cycles: ChampSim minimizes CPI, Scarab EDP per instruction
squared. LIMO is the spsa tuner; hillclimb and mab are the hill-climbing and multi-armed-bandit tuners it is
compared with. ChampSim/tuning/ and scarab/tuning/ hold the same settings as JSON files.
"""

_PYTHIA = {"module": "pythia", "name": "dyn_degree_grouped", "values": [-4, -3, -2, -1, 0, 1, 2, 3, 4]}
_MOCKINGJAY = {"module": "mockingjay", "name": "flexmin_penalty", "values": [0, 0.5, 1, 1.5, 2, 2.5, 3, 3.5, 4]}
_STREAM = {"module": "stream", "name": "level", "values": [1, 2, 3, 4, 5]}
_DVFS = {"module": "dvfs", "name": "freq_ghz", "values": [2.4, 2.8, 3.2, 3.6, 4.0]}
_PADC = [{"module": "padc", "name": "promotion_threshold", "values": [0.55, 0.7, 0.85, 0.925, 1.0]},
         {"module": "padc", "name": "drop_scale", "values": [0.25, 0.5, 1, 2, 4]}]


def _tuners(params, spsa):
    return {
        "spsa": {"algorithm": "spsa", "epoch_cycles": 500000, "seed": 1, "spsa": spsa, "params": params},
        "mab": {"algorithm": "mab", "epoch_cycles": 500000, "mab": {"gamma": 0.999, "c": 0.04}, "params": params},
        "hillclimb": {"algorithm": "hillclimb", "epoch_cycles": 500000, "hillclimb": {"step": 1, "accept_margin": 0},
                      "params": params},
    }


def _spsa(params, epoch=500000, a=2, c=2, **spsa):
    return {"algorithm": "spsa", "epoch_cycles": epoch, "seed": 1, "spsa": {"a": a, "c": c, **spsa}, "params": params}


# Figs 11 and 12: LIMO's sensitivity to its epoch (cycles), update gain a and perturbation c, each varied with the
# other two at the paper's setting (500K cycles, a = 2, c = 2)
SWEEP_CENTRE = {"epoch": 500000, "a": 2, "c": 2}
SWEEP = [("epoch", [300000, 400000, 500000, 600000, 700000]), ("a", [0.5, 1, 2, 4, 8]), ("c", [1.5, 1.75, 2, 2.25, 2.5])]


def _num(x):
    return f"{x:g}".replace(".", "p")


def _sweep_cells():
    """[(panel, x label, row, setting)] in the figure's order; the paper's setting is in every panel"""
    out = []
    for key, values in SWEEP:
        for v in values:
            st = dict(SWEEP_CENTRE, **{key: v})
            row = f"spsa_e{st['epoch'] // 1000}k_a{_num(st['a'])}_c{_num(st['c'])}"
            out.append((key, f"{v // 1000}" if key == "epoch" else f"{v:g}", row, st))
    return out


SWEEP_CELLS = _sweep_cells()

# Fig13: LIMO as its search space grows. spsa_d02 tunes the paper's two knobs; each next row adds one of Pythia's ten
# rewards (the five base ones, then their high-bandwidth twins), each over 9 values from 0 to twice its default
# (Pythia's own, ChampSim/prefetcher/pythia/pythia_params.h). Pythia rounds a reward half away from zero.
REWARDS = [("reward_incorrect", -8), ("reward_correct_untimely", 12), ("reward_correct_timely", 20), ("reward_none", -4),
           ("reward_out_of_bounds", -12), ("reward_hbw_incorrect", -14), ("reward_hbw_correct_untimely", 12),
           ("reward_hbw_correct_timely", 20), ("reward_hbw_none", -2), ("reward_hbw_out_of_bounds", -12)]


def _reward(name, default):
    values = sorted(default * k / 4 for k in range(9))
    return {"module": "pythia", "name": name, "values": [int(v) if v == int(v) else v for v in values]}


KNOB_CELLS = [("d", str(d), f"spsa_d{d:02d}") for d in range(2, 3 + len(REWARDS))]  # (panel, x label, row)

TUNERS = {
    "champsim": _tuners([_PYTHIA, _MOCKINGJAY], {"a": 2, "c": 2}),
    "champsim_padc": _tuners([_PYTHIA, _MOCKINGJAY, *_PADC], {"a": 2, "c": 2}),
    "scarab": _tuners([_STREAM, _DVFS], {"a": 2, "c": 2, "s": 24}),
    "scarab_padc": _tuners([_STREAM, _DVFS, *_PADC], {"a": 2, "c": 2, "s": 24}),
    "champsim_sweep": {row: _spsa([_PYTHIA, _MOCKINGJAY], **st) for _, _, row, st in SWEEP_CELLS},
    "scarab_sweep": {row: _spsa([_STREAM, _DVFS], **st, s=24) for _, _, row, st in SWEEP_CELLS},
    "champsim_knobs": {row: _spsa([_PYTHIA, _MOCKINGJAY, *(_reward(*r) for r in REWARDS[:int(x) - 2])])
                       for _, x, row in KNOB_CELLS},
}
