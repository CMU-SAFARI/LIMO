#!/usr/bin/env python3
"""Generate a slurm jobfile for ChampSim: every experiment runs on every trace.

  scripts/champsim/create_jobs.py --exp <dir>/exp.csv --tlist <dir>/tlist.csv --out-dir <runs>

writes <dir>/jobfile.sh; its jobs run in <runs>/ and leave <trace>.<exp>.{json,out,err}
there. scripts/limo.py runs it for each figure (README.md, "Running Experiments").
A trace list's optional TraceArgs column holds options for that trace's jobs, after the
experiment's Cmd (e.g. --cloudsuite for CloudSuite's traces).
"""
import argparse
import sys
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent.parent))
from slurm_common import add_slurm_args, check_trace_list, output_dir_for, read_csv, substitute, write_jobs

WRAPPER = Path(__file__).resolve().parent / "wrapper.sh"


def main():
    parser = argparse.ArgumentParser(description="Generate a ChampSim slurm jobfile (experiments x traces).")
    parser.add_argument("--tlist", required=True, help="Trace list CSV")
    parser.add_argument("--exp", required=True, help="Experiment list CSV (ExpName,Exe,Cmd)")
    parser.add_argument("--out", default=None, help="Jobfile (default: jobfile.sh next to --exp)")
    parser.add_argument("--out-dir", default=None, help="Where jobs run and write outputs (default: the experiment's _o directory)")
    parser.add_argument("--trace-major", action="store_true",
                        help="Order the jobs trace by trace (every experiment of the first trace, then the next) instead of "
                             "experiment by experiment; with a trace list sorted slowest first, the slowest jobs are queued first")
    add_slurm_args(parser)
    args = parser.parse_args()

    exp_dir = Path(args.exp).resolve().parent
    out_dir = Path(args.out_dir).resolve() if args.out_dir else output_dir_for(exp_dir)
    jobfile = Path(args.out) if args.out else exp_dir / "jobfile.sh"

    traces = read_csv(args.tlist)
    experiments = read_csv(args.exp)
    tracepath_cols = check_trace_list(traces)
    if not experiments:
        raise RuntimeError("experiment list has no data rows")
    for col in ("ExpName", "Exe", "Cmd"):
        if col not in experiments[0]:
            raise RuntimeError(f"experiment list missing required column: {col}")

    jobs = []
    for ei, exp in enumerate(experiments):
        exp_name = exp["ExpName"].strip()
        if not exp_name:
            continue
        for ti, tr in enumerate(traces):
            trace_name = (tr.get("TraceName") or "").strip()
            names = dict(trace_name=trace_name, exp_name=exp_name)
            trace_paths = [substitute(tr[c].strip(), exp_dir, **names) for c in tracepath_cols if (tr.get(c) or "").strip()]
            if not trace_name or not trace_paths:
                continue
            job = f"{trace_name}.{exp_name}"
            exe = substitute(exp["Exe"].strip(), exp_dir, **names)
            cmd = substitute((exp.get("Cmd") or "").strip(), exp_dir, **names)
            trace_args = substitute((tr.get("TraceArgs") or "").strip(), exp_dir, **names)
            if trace_args:
                cmd = f"{cmd} {trace_args}"
            jobs.append(((ti, ei) if args.trace_major else (ei, ti), job, f"{WRAPPER} {exe} \"{cmd} --json {job}.json {' '.join(trace_paths)}\""))
    jobs = [(job, command) for _, job, command in sorted(jobs, key=lambda j: j[0])]

    classes = write_jobs(jobfile, jobs, out_dir, "{job}.json", args)
    print(f"Wrote {jobfile} with {len(jobs)} jobs{' (job arrays)' if args.array else ''} (outputs in {out_dir}):")
    for opts, n in classes.items():
        print(f"  {n:5d} x {opts}")


if __name__ == "__main__":
    main()
