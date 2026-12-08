"""The simulators: their executables, the options of each configuration the figures run, and the metrics
collected from every run.
"""
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]  # the repository

# Executables, which scripts/build.sh builds
CHAMPSIM_BIN = ROOT / "ChampSim" / "bin"  # one executable per ChampSim/dpc4/<name>.json
SCARAB_BIN = ROOT / "scarab" / "src" / "build" / "opt" / "scarab"
SCARAB_PARAMS = ROOT / "scarab" / "src" / "PARAMS.sunny_cove"

# Options of each configuration (ChampSim: the executables' config names; Scarab: options after PARAMS.sunny_cove)
CS_1C = "--warmup-instructions=50000000 --simulation-instructions=200000000 --heartbeat-interval=10000000"
CS_4C = "--warmup-instructions=10000000 --simulation-instructions=100000000 --heartbeat-interval=10000000"
NOPF_1C, PF_1C = "1C.400mtps.no.no.lru", "1C.400mtps.berti.pythia.mockingjay"
NOPF_4C, PF_4C = "4C.1600mtps.no.no.lru", "4C.1600mtps.berti.pythia.mockingjay"
SC_1C = ("--frontend memtrace --inst_limit 250000000 --power_intf_on 1 --power_intf_enable_scaling 1 "
         "--pref_throttlefb_on 0 --stream_prefetch_n 4 --stream_length 64")
# 4C: every core runs (its trace replayed from the start when it ends) until the slowest has run 100M instructions
SC_4C = ("--frontend memtrace --inst_limit 100000000 --exit_cond slowest_done --memtrace_replay 1 --power_intf_on 1 "
         "--power_intf_enable_scaling 1 --pref_throttlefb_on 0 --stream_prefetch_n 4 --stream_length 64")
SC_4C_MEM = "--l1_size 8388608 --pref_stream_per_core_enable 1"  # 8 MB shared L1 (LLC), per-core stream prefetchers

# The metrics collected from every run (scripts/champsim/rollup_csv.py, scripts/scarab/rollup_csv.py).
# ChampSim: name = [path into its JSON output]; Scarab: name = <stat file>:<STAT>; later lines may combine earlier ones.
METRICS = {
    ("champsim", 1): [
        'cycles = [0]["roi"]["cores"][0]["cycles"]',
        'instructions = [0]["roi"]["cores"][0]["instructions"]',
        "ipc = instructions/cycles",
    ],
    ("champsim", 4): [  # each core's region of interest
        *(line for c in range(4) for line in (f'cycles{c} = [0]["roi"]["cores"][{c}]["cycles"]',
                                              f'instructions{c} = [0]["roi"]["cores"][{c}]["instructions"]')),
        *(f"ipc{c} = instructions{c}/cycles{c}" for c in range(4)),
    ],
    ("scarab", 1): [
        "cycles = core.stat.0.out:NODE_CYCLE",
        "instructions = core.stat.0.out:NODE_INST_COUNT",
        "energy = power.stat.0.out:ENERGY",
        "time = power.stat.0.out:TIME",
        "ipc = instructions / cycles",
        "edp_inst2 = energy * 1e9 / instructions * time * 1e9 / instructions",
    ],
    ("scarab", 4): [
        "energy = power.stat.0.out:ENERGY",
        "time = power.stat.0.out:TIME",
        *(f"inst{c} = core.stat.{c}.out:NODE_INST_COUNT" for c in range(4)),
        "instructions = inst0 + inst1 + inst2 + inst3",
        "edp_inst2 = energy * 1e9 / instructions * time * 1e9 / instructions",
    ],
}

# How a figure's runs become one number per workload and row, relative to the figure's reference row:
#   speedup   ChampSim 1C: cycles(reference) / cycles(row), the same instructions
#   speedup4  ChampSim 4C: geomean over the cores of ipc<c>(row) / ipc<c>(reference)
#   edp       Scarab: edp_inst2(row) / edp_inst2(reference), energy x delay per instruction squared
# and each group's value is the geomean over its workloads.
