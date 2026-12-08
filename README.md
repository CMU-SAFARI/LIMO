# LIMO: A Lightweight, Multi-Objective Framework for Jointly Optimizing Microarchitectural Policies via Online Stochastic Gradient Estimation

LIMO is a lightweight online optimization framework that tunes multiple design parameters across multiple policies at the same time.

## Building the Simulators

### 0. Prerequisite

This repository has been tested with the following system configuration:
- Red Hat Enterprise Linux 10.3
- GCC/G++ 11.4.0
- CMake 3.31.8
- GNU Make 4.4.1
- Python 3.12.16, with pandas 3.1.0, scipy 1.18.1 and matplotlib 3.11.2
- git 2.52.1
- curl 8.12.1
- huggingface_hub 2.6.0
- slurm 25.05.4

Only `bash`, `git`, `curl`, `tar` and `python3` need to be on the system: step 2 installs the compiler, CMake, Make and Python at exactly these versions.
The traces need 135 GB of disk.

### 1. Clone the repository
```bash
git clone --recursive https://github.com/CMU-SAFARI/LIMO.git
cd LIMO
```
`--recursive` also clones the simulators' dependencies, which are git submodules: vcpkg, XED, DynamoRIO, Ramulator 2, yaml-cpp, fmt and mbuild.

### 2. Set up the environment
```bash
scripts/setup.sh
```
This installs, under `tools/`, the toolchain listed above (from conda-forge, as locked in [`scripts/toolchain-linux-64.txt`](scripts/toolchain-linux-64.txt)), the PIN kit of Intel SDE 9.44 that Scarab builds against, McPAT and CACTI for Scarab's power model (with the fixes in [`scripts/patches/`](scripts/patches/)), and ChampSim's libraries.
It downloads them, so run it where there is internet access.
It is safe to rerun.
Every script loads this environment itself ([`scripts/env.sh`](scripts/env.sh)), so the shell needs no further setup.


### 3. Build the simulators
```bash
scripts/build.sh
```
This builds both simulators.
It needs no internet access.

### 4. Verify the build
```bash
ls ChampSim/bin scarab/src/build/opt/scarab
# Should show: scarab/src/build/opt/scarab, and in ChampSim/bin:
#   1C.400mtps.berti.pythia.mockingjay  1C.400mtps.no.no.lru  4C.1600mtps.berti.pythia.mockingjay  4C.1600mtps.no.no.lru
```

The build produces four ChampSim binaries, for 1 and 4 cores, each with Berti, Pythia and Mockingjay (the static default) and with no prefetchers and LRU (the reference of the speedups), and one Scarab binary.


## Obtaining Traces
The evaluation uses **200 workload traces** (134.7 GB), 100 for each simulator.


### Download Instructions

1. Install the Hugging Face command-line tool, `hf` (no account is needed)
```bash
pip install -U huggingface_hub
```
2. Download the workload traces into `traces/`, where the scripts look for them
```bash
hf download safari-research-group/limo-workloads --repo-type dataset --revision v1.0 \
    --include "ChampSim/*" --include "scarab/*" --local-dir traces
```

If the download stops, run it again: it fetches only what is missing.
If `hf` is not found, `pip` put it in a directory that is not on `PATH`, such as `~/.local/bin`.


## Running Experiments

### Using the LIMO Tool

Before launching the experiments, set your Slurm cluster's partition in [`scripts/config/slurm.py`](scripts/config/slurm.py).
`limo.py` submits every simulation as a single-CPU Slurm job, with these two settings; the defaults are those of the authors' cluster, so change them:

| Setting | What it sets | Default | What to set it to |
|---|---|---|---|
| `PARTITION` | the partition of every job (`sbatch --partition`) | `"cpu_part"` | one of your cluster's partitions that runs single-CPU jobs; `sinfo -s` lists them |
| `SBATCH_OPTIONS` | any other `sbatch` options, for every job | `""` | e.g. `"--account=<account>"`, `"--qos=<qos>"` or `"--time=2-00:00:00"`, if your cluster needs them |

Each job gets the partition's default time limit, unless `SBATCH_OPTIONS` sets `--time`; `scontrol show partition <partition>` shows a partition's `DefaultTime` and `MaxTime`.
Most simulations take a few hours.

For example, on a cluster whose partition `cpu` allows two days and which requires an account:

```python
PARTITION = "cpu"
SBATCH_OPTIONS = "--account=<account> --time=2-00:00:00"
```

To check the settings without submitting anything, add `--dry-run` to `-L`.
It prints the `sbatch` options of the figure's job arrays (of at most 1,000 jobs each).
With the example above, `python3 scripts/limo.py -L Fig6 --dry-run` prints:

```
Fig6: dry run: <repository>/results/Fig6/jobfile.sh
400 jobs: 0 finished ({job}/job.success), 0 queued, 400 to submit
array 1: 400 jobs with '-p cpu --mincpus=1 -c 1 --mem=7G --account=<account> --time=2-00:00:00', ...
done: 400 jobs in 1 array(s)
```

The `limo.py` script provides a simple push-button interface to reproduce the results of the paper.
The script should be used as follows:

```bash
# Launch experiments (requires Slurm cluster)
python3 scripts/limo.py -L <FigureID>
# Summarize results from simulation outputs
python3 scripts/limo.py -S <FigureID>
# Relaunch failed experiments
python3 scripts/limo.py -R <FigureID>
# Visualize results
python3 scripts/limo.py -V <FigureID>
```

The FigureID can take any value from the following list, or `all`.
Each ID corresponds to the respective figure in the paper.

| FigureID | Description | Simulations |
|--------|-------------|---:|
| Fig5 | ChampSim, 1 core: IPC speedup of LIMO, hill climbing and MAB over no prefetching | 500 |
| Fig6 | Scarab, 1 core: EDP of LIMO, hill climbing and MAB, normalized to the static default | 400 |
| Fig7 | ChampSim, 4 cores (60 mixes): IPC speedup over no prefetching | 300 |
| Fig8 | Scarab, 4 cores (60 mixes): normalized EDP | 240 |
| Fig9 | as Fig5, with PADC, its two design parameters tuned too | 500 |
| Fig10 | as Fig6, with PADC, its two design parameters tuned too | 500 |
| Fig11 | ChampSim, 1 core: LIMO's sensitivity to its epoch (300K to 700K cycles), update gain a (0.5 to 8) and perturbation c (1.5 to 2.5) | 1,500 |
| Fig12 | Scarab, 1 core: LIMO's sensitivity to its epoch (300K to 700K cycles), update gain a (0.5 to 8) and perturbation c (1.5 to 2.5) | 1,400 |
| Fig13 | ChampSim, 1 core: LIMO tuning 2 to 12 design parameters (its two, then Pythia's ten rewards, one at a time) | 1,300 |

All figures together run 6,640 simulations.

### Example: Reproducing Figure 5

```bash
# 1. Launch experiments (on Slurm cluster)
python3 scripts/limo.py -L Fig5

# 2. Wait for jobs to complete (check with squeue, or with -S)
# Fig5 runs 500 simulations.

# 3. Summarize results
python3 scripts/limo.py -S Fig5

# 4. Relaunch experiments, if needed (and summarize again)
python3 scripts/limo.py -R Fig5
python3 scripts/limo.py -S Fig5

# 5. Visualize
python3 scripts/limo.py -V Fig5
```

- `-L` submits only the simulations that have not finished and are not queued, so it is safe to rerun.
  It first checks that every trace and binary the figure needs is there.
- `-S` starts with the progress, e.g. `Fig5: 500 simulations: 480 finished, 20 queued or running, 0 failed`, and counts the failed simulations by cause: `oom`, `timeout` or an exit code.
- `-R` resubmits the failed simulations, unchanged.
  `results/<FigureID>/runs/<workload>.<row>.err` and the Slurm logs in `results/<FigureID>/runs/slurm/` say why they failed.

## Understanding Results

### Experiment Output

Simulation outputs are stored in `results/<FigureID>/runs/`:
- `<workload>.<row>.out` - Simulation output (ChampSim's statistics; Scarab's are in the folder `<workload>.<row>/`)
- `<workload>.<row>.json` - ChampSim's statistics, as JSON
- `<workload>.<row>.tuner.csv` - The tuner's log, one row per iteration (Scarab's is `<workload>.<row>/tuner.csv`)
- `<workload>.<row>.err` - Error/debug output
- `slurm/` - Slurm's logs

### Aggregated CSV Files

Aggregated results are in `results/<FigureID>/`, written by `-S`:

| File | Description |
|--------|-------------|
| `rollup.csv` | every simulation's metrics: `Trace`, `Exp` (the row), the metrics (`cycles`, `instructions`, `ipc`; for Scarab also `energy`, `time` and `edp_inst2`) and `Filter` (1 if all experiments for this trace completed) |
| `per_workload.csv` | each workload's speedup or normalized EDP, per row |
| `summary.csv` | each group's geomean, per row: the numbers `-S` prints |

`-V` adds the figure, `<FigureID>.pdf` (and `.png`); for Figs 11 to 13 also `pertrace.csv` and `<FigureID>.csv`, the box plots' data.
The inputs `-L` wrote are there too: `tlist.csv`, `exp.csv`, `tuners/`, `metrics.mfile` and `jobfile.sh`.

## Brief Code Walkthrough

This repository is organized as follows:

```
LIMO/
├── ChampSim/                 # ChampSim, with LIMO
│   ├── src/tuning.cc         # The online tuners: SPSA (LIMO), MAB, hill climbing
│   ├── inc/tuning.h
│   ├── dpc4/                 # The 1- and 4-core configurations the paper runs
│   ├── tuning/               # The tuners' settings in the paper (spsa.json is LIMO)
│   └── ...
├── scarab/                   # Scarab, with LIMO
│   ├── src/tuning/           # The online tuners, minimizing EDP
│   ├── tuning/               # The tuners' settings in the paper (spsa.json is LIMO)
│   └── ...
├── scripts/                  # Experiment management scripts
│   ├── limo.py               # Main entry point for experiments
│   ├── config/               # Experiment configurations
│   │   ├── slurm.py          # Slurm settings: the only file to edit
│   │   ├── traces.py         # Where the traces are, and each trace's file
│   │   ├── workloads.py      # Each figure's workloads: 1-core traces and 4-core mixes
│   │   ├── simulators.py     # The binaries, each configuration's options, and the metrics
│   │   ├── tuners.py         # The tuners' settings
│   │   └── figures.py        # Each figure's rows, reference, groups and plot
│   ├── champsim/, scarab/    # Job generation (create_jobs.py), job wrapper, result aggregation (rollup_csv.py)
│   ├── plot_summary.py       # Visualization: the bar figures (Figs 5 to 10)
│   ├── plot_sweep_box.py     # Visualization: the box plots (Figs 11 to 13)
│   ├── setup.sh              # Installs the toolchain and tools
│   ├── build.sh              # Builds the simulators
│   ├── env.sh                # The environment of the builds and jobs
│   └── patches/              # The fixes setup.sh applies to McPAT and CACTI
├── traces/                   # Trace files (user must download)
├── results/                  # Experiment outputs, one folder per figure (generated)
└── tools/                    # The toolchain and tools (generated by setup.sh)
```

- LIMO and the two other tuners are in `ChampSim/src/tuning.cc` and `scarab/src/tuning/tuning.cc`.
  Each tuner is a class whose `next()` takes the last epoch's loss and returns the design parameters for the next epoch: `spsa` is LIMO, `mab` and `hillclimb` the others.
- In ChampSim, `champsim::tuning::tick()` is called every cycle by `do_cycle()` in `src/champsim.cc`.
  At the end of every epoch, it computes the epoch's CPI (`epoch_cpi()`, the geomean over the cores), passes it to the tuner's `next()`, and applies the design parameter values it returns (`apply_point()`).
  Modules register their design parameter values with `champsim::tuning::register_knob()`: Pythia in `prefetcher/pythia/pythia.cc`, Mockingjay in `replacement/mockingjay/mockingjay.cc` and PADC in `src/dram_controller.cc`.
- In Scarab, `tuning_cycle()` is called every cycle by `src/cmp_model.c`.
  At the end of every epoch, `end_epoch()` runs the power model on the epoch (`power_intf_interval()`: McPAT and CACTI) for its energy, computes the EDP per instruction², and passes it to the tuner's `next()`.
  The knobs, the stream prefetcher's level, each core's frequency and PADC's, are registered in `register_knobs()`.
  The tuner needs the power model (`--power_intf_on 1`).
- The tuner and its knobs are set in a JSON file, given to ChampSim with `--tuner-config` and to Scarab with `--tuner_config`.
  Without it, nothing changes.