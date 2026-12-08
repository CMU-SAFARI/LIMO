#!/usr/bin/env python3
"""Generate a slurm jobfile for Scarab trace-frontend runs: every experiment runs on
every trace, each job through scarab/bin/scarab_launch.py --trace in its own simdir.

  scripts/scarab/create_jobs.py --exp <dir>/exp.csv --tlist <dir>/tlist.csv --out-dir <runs>

writes <dir>/jobfile.sh; its jobs run in <runs>/ and leave <trace>.<exp>/ (PARAMS.in,
*.stat.*.out, job.success) and <trace>.<exp>.{out,err} there. scripts/limo.py runs it for
each figure (README.md, "Running Experiments").
"""
import argparse
import sys
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent.parent))
from slurm_common import (LIMO_ROOT, add_slurm_args, check_trace_list, output_dir_for, read_csv, substitute,
                          write_jobs)

WRAPPER = Path(__file__).resolve().parent / "wrapper.sh"
SCARAB_LAUNCH = LIMO_ROOT / "scarab" / "bin" / "scarab_launch.py"
ENV_SH = LIMO_ROOT / "scripts" / "env.sh"


def main():
    parser = argparse.ArgumentParser(description="Generate a Scarab slurm jobfile (experiments x traces).")
    parser.add_argument("--tlist", required=True, help="Trace list CSV")
    parser.add_argument("--exp", required=True, help="Experiment list CSV (ExpName,Params[,ScarabBin,ScarabArgs,Env])")
    parser.add_argument("--out", default=None, help="Jobfile (default: jobfile.sh next to --exp)")
    parser.add_argument("--out-dir", default=None, help="Where jobs run and write outputs (default: the experiment's _o directory)")
    parser.add_argument("--trace-major", action="store_true",
                        help="Order the jobs trace by trace (every experiment of the first trace, then the next) instead of "
                             "experiment by experiment; with a trace list sorted slowest first, the slowest jobs are queued first")
    parser.add_argument("--launcher-python", default="python3",
                        help="Python on the compute nodes that runs scarab_launch.py (needs pandas; default: python3)")
    add_slurm_args(parser, cpus_help="CPUs per job (use 4 for --power_intf_on runs: McPAT's solver threads "
                                     "serialize in a 1-core cgroup; default: 1)")
    args = parser.parse_args()

    exp_dir = Path(args.exp).resolve().parent
    out_dir = Path(args.out_dir).resolve() if args.out_dir else output_dir_for(exp_dir)
    jobfile = Path(args.out) if args.out else exp_dir / "jobfile.sh"

    traces = read_csv(args.tlist)
    experiments = read_csv(args.exp)
    tracepath_cols = check_trace_list(traces)
    if not experiments:
        raise RuntimeError("experiment list has no data rows")
    for col in ("ExpName", "Params"):
        if col not in experiments[0]:
            raise RuntimeError(f"experiment list missing required column: {col}")

    jobs = []
    for ei, exp in enumerate(experiments):
        exp_name = exp["ExpName"].strip()
        if not exp_name or not exp["Params"].strip():
            continue
        for ti, tr in enumerate(traces):
            trace_name = (tr.get("TraceName") or "").strip()
            names = dict(trace_name=trace_name, exp_name=exp_name)
            trace_paths = [substitute(tr[c].strip(), exp_dir, **names) for c in tracepath_cols if (tr.get(c) or "").strip()]
            if not trace_name or not trace_paths:
                continue
            job = f"{trace_name}.{exp_name}"
            params = substitute(exp["Params"].strip(), exp_dir, **names)
            scarab_bin = substitute((exp.get("ScarabBin") or "").strip(), exp_dir, **names)
            scarab_args = substitute((exp.get("ScarabArgs") or "").strip(), exp_dir, **names)
            # Optional VAR=value assignments prefixed to the launch command, so jobs
            # are self-contained
            env = substitute((exp.get("Env") or "").strip(), exp_dir, **names)
            if "'" in scarab_args:
                raise RuntimeError(f"ScarabArgs for {exp_name} contains a single quote, which breaks the wrapper quoting")

            trace_flags = " ".join(f"--trace {p}" for p in trace_paths)
            scarab_flag = f"--scarab {scarab_bin} " if scarab_bin else ""
            # scarab_launch.py passes --num_cores 0 in trace mode; scarab's params are
            # last-wins and --scarab_args comes last, so override it there
            inner_args = f"--num_cores {len(trace_paths)} {scarab_args}".strip()
            # scripts/env.sh points the power model at McPAT and CACTI
            payload = (
                f". {ENV_SH} && {env + ' ' if env else ''}{args.launcher_python} {SCARAB_LAUNCH} {trace_flags} "
                f"--params {params} --simdir {job} {scarab_flag}--scarab_args '{inner_args}'"
            )
            jobs.append(((ti, ei) if args.trace_major else (ei, ti), job, f"{WRAPPER} {job} \"{payload}\""))
    jobs = [(job, command) for _, job, command in sorted(jobs, key=lambda j: j[0])]

    classes = write_jobs(jobfile, jobs, out_dir, "{job}/job.success", args)
    print(f"Wrote {jobfile} with {len(jobs)} jobs{' (job arrays)' if args.array else ''} (outputs in {out_dir}):")
    for opts, n in classes.items():
        print(f"  {n:5d} x {opts}")


if __name__ == "__main__":
    main()
