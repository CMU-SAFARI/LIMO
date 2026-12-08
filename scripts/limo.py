#!/usr/bin/env python3
"""LIMO: reproduce the paper's Figures 5 to 13.

  python3 scripts/limo.py -L Fig5    launch: submit the figure's simulations to Slurm (those not finished or queued)
  python3 scripts/limo.py -S Fig5    summarize: how many finished, and the results so far
  python3 scripts/limo.py -R Fig5    relaunch: resubmit the failed simulations, as they were
  python3 scripts/limo.py -V Fig5    visualize: draw the figure

The figure is Fig5 .. Fig13 (or just 5 .. 13), or `all`. The Slurm settings are in scripts/config/slurm.py, and
the traces are in traces/ (scripts/config/traces.py). Everything a figure produces goes to results/<figure>/.
"""
import argparse
import csv
import fnmatch
import json
import math
import os
import re
import subprocess
import sys
from collections import defaultdict
from pathlib import Path

HERE = Path(__file__).resolve().parent
ROOT = HERE.parent

# Run in the repository's environment (scripts/env.sh: the toolchain's Python, the tools' paths), so the shell
# needs no setup
if os.environ.get("LIMO_ROOT") is None or Path(os.environ["LIMO_ROOT"]).resolve() != ROOT:
    os.execvp("bash", ["bash", "-c", '. "$1/scripts/env.sh" && shift && exec python3 "$@"',
                       "limo", str(ROOT), str(Path(__file__).resolve()), *sys.argv[1:]])

sys.path.insert(0, str(HERE))
import config as C  # noqa: E402

SCRIPTS = ROOT / "scripts"
FIG_NAMES = list(C.FIGURES)


def f3(v):
    """3 decimals of the value rounded to the 4 that summary.csv keeps, so that the two agree"""
    return f"{float(f'{v:.4f}'):.3f}"


class Figure:
    def __init__(self, name, only=None):
        self.name = name
        self.spec = C.FIGURES[name]
        self.sim = self.spec["sim"]
        self.cores = self.spec["cores"]
        self.rows = self.spec["rows"]
        self.dir = C.OUT_DIR / name
        self.runs = self.dir / "runs"
        self.traces = C.CHAMPSIM_TRACES if self.sim == "champsim" else C.SCARAB_TRACES
        wl = getattr(C, self.spec["workloads"])
        if self.cores == 1:
            wl = [(w, g, (w,)) for w, g in wl]
        if only:
            wl = [x for x in wl if any(fnmatch.fnmatchcase(x[0], g) for g in only.split(","))]
            if not wl:
                sys.exit(f"{name}: --only {only} matches no workload")
        self.workloads = wl  # (name, group, component traces)
        self.probe = "{job}.json" if self.sim == "champsim" else "{job}/job.success"

    def path(self, trace):
        return str(C.TRACE_DIR / self.traces[trace])

    def jobs(self):
        return [f"{w[0]}.{r}" for w in self.workloads for r in self.rows]

    def done(self, job):
        return (self.runs / self.probe.format(job=job)).exists()

    def trace_args(self, components):
        cs = [c for c, t in enumerate(components) if t in C.CLOUDSUITE_FORMAT]
        if not cs:
            return ""
        if self.cores == 1 or len(cs) == self.cores:
            return "--cloudsuite"
        return f"--cloudsuite-cores {','.join(map(str, cs))}"

    # -- inputs: the trace list, configurations, tuners and metrics, from config/ -----------------------------------
    def write_inputs(self):
        (self.dir / "tuners").mkdir(parents=True, exist_ok=True)
        with open(self.dir / "tlist.csv", "w", newline="") as f:
            w = csv.writer(f, lineterminator="\n")
            cols = ["TraceName", "GROUP", *(f"TracePath{c}" for c in range(self.cores))]
            w.writerow(cols + (["TraceArgs"] if self.sim == "champsim" else []))
            for name, group, comps in self.workloads:
                row = [name, group, *(self.path(t) for t in comps)]
                w.writerow(row + ([self.trace_args(comps)] if self.sim == "champsim" else []))
        with open(self.dir / "exp.csv", "w", newline="") as f:
            w = csv.writer(f, lineterminator="\n")
            if self.sim == "champsim":
                w.writerow(["ExpName", "Exe", "Cmd"])
                for row, (exe, opts, tuner) in self.rows.items():
                    if tuner:
                        opts += f" --tuner-config {{exp_dir}}/tuners/{tuner}.json --tuner-log {{trace_name}}.{{exp_name}}.tuner.csv"
                    w.writerow([row, C.CHAMPSIM_BIN / exe, opts])
            else:
                w.writerow(["ExpName", "Params", "ScarabBin", "ScarabArgs"])
                for row, (_, opts, tuner) in self.rows.items():
                    if tuner:
                        opts += f" --tuner_config {{exp_dir}}/tuners/{tuner}.json"
                    w.writerow([row, C.SCARAB_PARAMS, C.SCARAB_BIN, opts])
        for row, (_, _, tuner) in self.rows.items():
            if tuner:
                (self.dir / "tuners" / f"{tuner}.json").write_text(
                    json.dumps(C.TUNERS[self.spec["tuners"]][tuner], indent=2) + "\n")
        (self.dir / "metrics.mfile").write_text("\n".join(C.METRICS[(self.sim, self.cores)]) + "\n")

    # -- launch ---------------------------------------------------------------------------------------------------
    def check(self):
        """Are the traces and binaries there?"""
        missing = sorted({self.path(t) for w in self.workloads for t in w[2] if not os.path.exists(self.path(t))})
        bins = {C.CHAMPSIM_BIN / exe for exe, _, _ in self.rows.values()} if self.sim == "champsim" else {C.SCARAB_BIN}
        nobin = sorted(str(b) for b in bins if not os.access(b, os.X_OK))
        if self.sim == "scarab":
            nobin += [str(ROOT / "tools" / t) for t in ("mcpat/mcpat", "cacti/cacti") if not os.access(ROOT / "tools" / t, os.X_OK)]
        for p in missing[:10]:
            print(f"  missing trace: {p}")
        if len(missing) > 10:
            print(f"  ... and {len(missing) - 10} more")
        if missing:
            print(f"  (download them into {C.TRACE_DIR}, README.md, \"Obtaining Traces\"; or set TRACE_DIR in scripts/config/traces.py)")
        if nobin:
            print(f"  not built yet: {', '.join(Path(b).name for b in nobin)}")
            if any(Path(b).name in ("mcpat", "cacti") for b in nobin):
                print(f"  first run the setup (it downloads, so it needs internet access): cd {ROOT} && scripts/setup.sh")
            print(f"  build the simulators (about 35 minutes with 16 CPUs): cd {ROOT} && scripts/build.sh")
        if missing or nobin:
            sys.exit(f"{self.name}: nothing launched")

    def launch(self, dry_run=False):
        self.check()
        self.write_inputs()
        self.runs.mkdir(parents=True, exist_ok=True)
        opts = f"--mem={self.spec['mem']} {C.SBATCH_OPTIONS}".strip()
        cmd = [sys.executable, str(SCRIPTS / self.sim / "create_jobs.py"), "--tlist", str(self.dir / "tlist.csv"),
               "--exp", str(self.dir / "exp.csv"), "--out", str(self.dir / "jobfile.sh"), "--out-dir", str(self.runs),
               "--trace-major", "--array", "--array-name", f"limo_{self.name}", "--partition", C.PARTITION,
               "--cpus", "1", f"--sbatch-opts={opts}"]  # =: a value starting with - is not an option
        out = subprocess.run(cmd, capture_output=True, text=True)
        if out.returncode:
            sys.exit(f"{self.name}: writing the jobfile failed:\n{out.stdout}{out.stderr}")
        # The jobfile submits the jobs not finished and not queued, as arrays of at most 1,000
        env = dict(os.environ, SLURM_USERNAME=os.environ.get("USER", ""), JOB_LIMIT="1000000", MAX_ARRAY="1000",
                   DRY_RUN="1" if dry_run else "0")
        print(f"{self.name}: {'dry run: ' if dry_run else ''}{self.dir / 'jobfile.sh'}", flush=True)
        if subprocess.run(["bash", str(self.dir / "jobfile.sh")], env=env).returncode:
            sys.exit(f"{self.name}: the jobfile failed")

    # -- progress -------------------------------------------------------------------------------------------------
    def queued(self):
        """This figure's jobs in the Slurm queue (each array's task list is its --comment)."""
        try:
            q = subprocess.run(["squeue", "-h", "-r", "-u", os.environ.get("USER", ""), "-o", "%k|%K"],
                               capture_output=True, text=True)
        except FileNotFoundError:  # no Slurm here
            return set()
        out, lists = set(), {}
        for line in q.stdout.splitlines():
            lst, _, idx = line.rpartition("|")
            if not lst.startswith(str(self.runs / "slurm")) or not idx.isdigit() or not os.path.exists(lst):
                continue
            if lst not in lists:
                lists[lst] = [l.split("\t", 1)[0] for l in open(lst)]
            if int(idx) <= len(lists[lst]):
                out.add(lists[lst][int(idx) - 1])
        return out

    def failures(self):
        """job -> (reason, Slurm log) of each unfinished job's latest attempt: oom, timeout or exit <code>."""
        latest = {}
        for log in (self.runs / "slurm").glob("*.log"):
            try:
                text = log.read_text(errors="replace")
            except OSError:
                continue
            m = re.match(r"^\[[^\]]+\] (\S+) on ", text)
            if not m:
                continue
            job, t = m.group(1), log.stat().st_mtime
            if job in latest and latest[job][0] >= t:
                continue
            if re.search(r"oom[-_ ]kill|Out Of Memory|OUT_OF_MEMORY|exceeded memory limit", text, re.I):
                why = "oom"
            elif re.search(r"DUE TO TIME LIMIT|TIMEOUT", text):
                why = "timeout"
            else:
                e = re.search(r"exited with (\d+)", text)
                why = f"exit {e.group(1)}" if e else "killed"
            latest[job] = (t, why, log)
        return {j: (why, log) for j, (_, why, log) in latest.items() if not self.done(j)}

    def progress(self):
        jobs = self.jobs()
        done = [j for j in jobs if self.done(j)]
        queued = self.queued() & set(jobs)
        fails = {j: v for j, v in self.failures().items() if j in jobs and j not in queued}
        rest = len(jobs) - len(done) - len(queued) - len(fails)
        print(f"{self.name}: {len(jobs)} simulations: {len(done)} finished, {len(queued)} queued or running, "
              f"{len(fails)} failed" + (f", {rest} not launched" if rest else ""))
        if fails:
            reasons = defaultdict(list)
            for j, (why, _) in fails.items():
                reasons[why.split()[0]].append(j)
            for why, js in sorted(reasons.items()):
                print(f"  {why}: {len(js)} ({', '.join(sorted(js)[:3])}{', ...' if len(js) > 3 else ''})")
            print(f"  -R relaunches them; runs/slurm/ and runs/<simulation>.err say why they failed")
        return fails

    # -- relaunch -------------------------------------------------------------------------------------------------
    def relaunch(self, dry_run=False):
        """Resubmit the failed simulations, as they were (with any others not finished and not queued)"""
        if self.progress():
            self.launch(dry_run)

    # -- summarize ------------------------------------------------------------------------------------------------
    def value(self, run, ref):
        m = self.spec["metric"]
        if m == "speedup":
            return float(ref["cycles"]) / float(run["cycles"])
        if m == "speedup4":
            return math.exp(sum(math.log(float(run[f"ipc{c}"]) / float(ref[f"ipc{c}"])) for c in range(4)) / 4)
        return float(run["edp_inst2"]) / float(ref["edp_inst2"])

    def summarize(self):
        if not (self.dir / "exp.csv").exists():
            sys.exit(f"{self.name}: not launched yet; run -L first")
        self.progress()
        self.write_inputs()
        out = subprocess.run([sys.executable, str(SCRIPTS / self.sim / "rollup_csv.py"),
                              "--tlist", str(self.dir / "tlist.csv"), "--exp", str(self.dir / "exp.csv"),
                              "--mfile", str(self.dir / "metrics.mfile"), "--results-dir", str(self.runs),
                              "--threads", str(min(8, os.cpu_count() or 1))], capture_output=True, text=True)
        if out.returncode:
            sys.exit(f"{self.name}: the rollup failed:\n{out.stderr}")
        (self.dir / "rollup.csv").write_text(out.stdout)
        runs = defaultdict(dict)
        for r in csv.DictReader(out.stdout.splitlines()):
            if r["Filter"] == "1":
                runs[r["Trace"]][r["Exp"]] = r
        ref = self.spec["reference"]
        shown = [r for r in self.rows if r != ref]
        listed = [g for g, _ in self.spec["groups"]] + self.spec["totals"]
        logs, per_wl = defaultdict(lambda: defaultdict(list)), []
        for name, group, _ in self.workloads:
            by = runs.get(name, {})
            if not all(r in by for r in self.rows):
                continue
            vals = {r: self.value(by[r], by[ref]) for r in shown}
            per_wl.append((name, group, vals))
            # in its group, in Homogeneous (4 cores: every mix that is not Het) and in the totals, where listed
            for k in [group, "Homogeneous" if group != "Het" else None, *self.spec["totals"]]:
                if k in listed:
                    for r, v in vals.items():
                        logs[k][r].append(math.log(v))
        groups = [g for g in listed if g in logs]
        geo = {g: {r: math.exp(sum(logs[g][r]) / len(logs[g][r])) for r in shown} for g in groups}
        with open(self.dir / "summary.csv", "w", newline="") as f:
            w = csv.writer(f, lineterminator="\n")
            w.writerow(["Group", "N", *shown])
            for g in groups:
                w.writerow([g, len(logs[g][shown[0]]), *(f"{geo[g][r]:.4f}" for r in shown)])
        with open(self.dir / "per_workload.csv", "w", newline="") as f:
            w = csv.writer(f, lineterminator="\n")
            w.writerow(["Workload", "Group", *shown])
            for name, group, vals in per_wl:
                w.writerow([name, group, *(f"{vals[r]:.6f}" for r in shown)])
        # The table
        what = "speedup over " + ref if self.spec["metric"].startswith("speedup") else "EDP normalized to " + ref
        print(f"\n{self.name}: {self.spec['title']}")
        print(f"{len(per_wl)} of {len(self.workloads)} workloads complete; geomean {what}")
        if not per_wl:
            return
        if "boxes" in self.spec:
            self.print_settings(groups, logs, geo)
            print(f"-> {self.dir}/summary.csv, per_workload.csv, rollup.csv")
            return
        width = max(8, *(len(r) + 2 for r in shown))
        print(f"{'Group':<13}{'N':>4}  " + "".join(f"{r:>{width}}" for r in shown))
        for g in groups:
            cells = [f3(geo[g][r]) for r in shown]
            print(f"{g:<13}{len(logs[g][shown[0]]):>4}  " + "".join(f"{c:>{width}}" for c in cells))
        print(f"-> {self.dir}/summary.csv, per_workload.csv, rollup.csv")

    def print_settings(self, groups, logs, geo):
        """Figs 11 to 13: one line per reference row and per setting (* = the paper's), one column per group"""
        b = self.spec["boxes"]
        bold = {key: x for key, _, x, _ in b["panels"]}
        lines = [(row, row) for row, _ in b["refs"]]
        lines += [(f"{panel} {x}" + (" *" if bold.get(panel) == x else ""), row) for panel, x, row in b["cells"]]
        cell = lambda g, r: f3(geo[g][r])
        width = max(7, *(len(g) + 2 for g in groups))
        print(f"{'':<14}" + "".join(f"{g:>{width}}" for g in groups))
        print(f"{'workloads':<14}" + "".join(f"{len(logs[g][lines[0][1]]):>{width}}" for g in groups))
        for label, row in lines:
            print(f"{label:<14}" + "".join(f"{cell(g, row):>{width}}" for g in groups))

    # -- visualize ------------------------------------------------------------------------------------------------
    def plot(self, src, out):
        plot = self.spec["plot"]
        cols, *rows = list(csv.reader(open(src)))
        cmd = [sys.executable, str(SCRIPTS / "plot_summary.py"), "--csv", str(src), "--out", str(out),
               "--config", f"{self.cores}C", "--ylabel", plot["ylabel"], "--bar-base", plot["bar_base"], "--only-listed"]
        cmd += [a for col, label in plot["series"] if col in cols for a in ("--series", f"{col}={label}")]
        if plot.get("reference"):  # the reference row too, as a bar at 1.0 (the Scarab figures' static default)
            cmd += ["--reference", plot["reference"]]
        groups = plot.get("groups") or self.spec["groups"] + [(t, t) for t in self.spec["totals"]]
        present = {r[0] for r in rows if r}  # partial results (e.g. the smoke test) lack some groups
        if not any(g in present for g, _ in groups):
            print(f"{self.name}: no workload has finished all its rows yet, nothing to draw")
            return
        cmd += [a for g, label in groups if g in present for a in ("--group", f"{g}={label}")]
        if plot.get("xtick_size"):
            cmd += ["--xtick-size", str(plot["xtick_size"])]
        if plot["bar_base"] == "floor":
            cmd += ["--ytick-step", "0.05"]
        out_run = subprocess.run(cmd, capture_output=True, text=True)
        if out_run.returncode:
            sys.exit(f"{self.name}: plotting failed:\n{out_run.stderr}")
        missing = [g for g, _ in groups if g not in present]
        print(f"{self.name}: {out} (and .png)" + (f"; no results yet for {', '.join(missing)}" if missing else ""))

    def plot_boxes(self, src, out):
        b = self.spec["boxes"]
        cmd = [sys.executable, str(SCRIPTS / "plot_sweep_box.py"), "--csv", str(src), "--out", str(out), "--ylabel", b["ylabel"]]
        for key, title, bold, labels in b["panels"]:
            cmd += ["--panel", f"{key}={title}", "--bold", f"{key}={bold}"] + (["--label", f"{key}={labels}"] if labels else [])
        cmd += [a for row, label in b["refs"] for a in ("--ref", f"{row}={label}")]
        run = subprocess.run(cmd, capture_output=True, text=True)
        if run.returncode:
            sys.exit(f"{self.name}: plotting failed:\n{run.stderr}")
        print(f"{self.name}: {out} (and .png)")

    def visualize_boxes(self):
        """Figs 11 to 13: box plots of -S's per_workload.csv"""
        b = self.spec["boxes"]
        src = self.dir / "per_workload.csv"
        per = list(csv.DictReader(open(src))) if src.exists() else []
        if per:
            with open(self.dir / "pertrace.csv", "w", newline="") as f:
                w = csv.writer(f, lineterminator="\n")
                w.writerow(["Panel", "X", "Trace", "Value"])
                for panel, x, row in [("ref", row, row) for row, _ in b["refs"]] + list(b["cells"]):
                    w.writerows([panel, x, r["Workload"], r[row]] for r in per)
            self.plot_boxes(self.dir / "pertrace.csv", self.dir / f"{self.name}.pdf")
        else:
            print(f"{self.name}: no results summarized yet (-S)" if not src.exists()
                  else f"{self.name}: no workload has finished all its rows yet, nothing to draw")

    def visualize(self):
        self.dir.mkdir(parents=True, exist_ok=True)
        if "boxes" in self.spec:
            return self.visualize_boxes()
        if (self.dir / "summary.csv").exists():
            self.plot(self.dir / "summary.csv", self.dir / f"{self.name}.pdf")
        else:
            print(f"{self.name}: no results summarized yet (-S)")


def figure_names(arg):
    if arg.lower() == "all":
        return FIG_NAMES
    name = "Fig" + arg[3:] if arg.lower().startswith("fig") else "Fig" + arg
    if name not in C.FIGURES:
        raise argparse.ArgumentTypeError(f"{arg}: not one of {', '.join(FIG_NAMES)} (or all)")
    return [name]


def main():
    p = argparse.ArgumentParser(prog="limo.py", description=__doc__.split("\n")[0],
                                epilog=__doc__.split("\n", 2)[2], formatter_class=argparse.RawDescriptionHelpFormatter)
    mode = p.add_mutually_exclusive_group(required=True)
    mode.add_argument("-L", "--launch", dest="mode", action="store_const", const="launch", help="launch")
    mode.add_argument("-S", "--summarize", dest="mode", action="store_const", const="summarize", help="summarize")
    mode.add_argument("-R", "--relaunch", dest="mode", action="store_const", const="relaunch", help="relaunch failed")
    mode.add_argument("-V", "--visualize", dest="mode", action="store_const", const="visualize", help="visualize")
    p.add_argument("figure", type=figure_names, help="Fig5 .. Fig13, or all")
    p.add_argument("--only", metavar="WORKLOADS", help="only these workloads (comma-separated, * allowed), e.g. a smoke test")
    p.add_argument("--dry-run", action="store_true", help="with -L or -R: show what would be submitted")
    args = p.parse_args()
    for name in args.figure:
        fig = Figure(name, args.only)
        if args.mode == "launch":
            fig.launch(args.dry_run)
        elif args.mode == "relaunch":
            fig.relaunch(args.dry_run)
        elif args.mode == "summarize":
            fig.summarize()
        else:
            fig.visualize()


if __name__ == "__main__":
    main()
