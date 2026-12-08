"""Shared plumbing of the slurm batch harnesses (scripts/champsim, scripts/scarab).

scripts/limo.py writes each figure's trace and experiment lists to results/<figure>/ and
the jobs' outputs go to results/<figure>/runs/. The generated jobfile is a self-contained
bash script: a throttling preamble that keeps the user's slurm queue below JOB_LIMIT, then
one sbatch command per job, each running in the output directory. Run it on the cluster
login node from anywhere: `bash results/<figure>/jobfile.sh`.
With --array the jobfile instead submits slurm job arrays (one per set of sbatch
options), skipping jobs that finished or are already queued; see ARRAY_JOBFILE.

Fields of the experiment and trace lists may use the placeholders {root} (the
repository), {exp_dir} (the directory of the experiment list), {trace_name} and {exp_name}.
"""

import csv
import fnmatch
import re
from pathlib import Path

LIMO_ROOT = Path(__file__).resolve().parent.parent

_TRACEPATH_COL_RE = re.compile(r"^TracePath(\d+)$")

SCRIPT_PREAMBLE = r"""#!/usr/bin/env bash
set -e

SLURM_USERNAME="${SLURM_USERNAME:-${USER}}"
JOB_LIMIT="${JOB_LIMIT:-800}"

# Count all jobs (running + pending) for the user
total_jobs() {
  squeue -u "${SLURM_USERNAME}" | tail -n +2 | wc -l
}

# Read and launch sbatch commands
while IFS= read -r sbatch_cmd; do
  [[ -z "$sbatch_cmd" ]] && continue

  # Wait until job queue is below limit
  while (( $(total_jobs) >= JOB_LIMIT )); do
    echo "[$(date)] Job queue is full (>= $JOB_LIMIT), waiting 1 second..."
    sleep 1s
  done

  echo "[$(date)] Submitting job:"
  echo "$sbatch_cmd"
  eval "$sbatch_cmd"
done <<'EOF'
"""

SCRIPT_EPILOGUE = "EOF\n"


def read_csv(path):
    """Rows of a CSV file, skipping empty lines and lines starting with #."""
    with open(path, newline="") as f:
        lines = [line for line in f if line.strip() and not line.lstrip().startswith("#")]
    return list(csv.DictReader(lines))


def tracepath_columns(fieldnames):
    """The TracePath<i> columns, in core order."""
    cols = []
    for name in fieldnames:
        m = _TRACEPATH_COL_RE.match(name.strip())
        if m:
            cols.append((int(m.group(1)), name.strip()))
    return [name for _, name in sorted(cols)]


def check_trace_list(traces):
    """Validate a trace list; returns its TracePath columns."""
    if not traces:
        raise RuntimeError("trace list has no data rows")
    if "TraceName" not in traces[0]:
        raise RuntimeError("trace list missing required column: TraceName")
    # Duplicate TraceNames make jobs race into the same output files
    names = [tr["TraceName"].strip() for tr in traces if (tr.get("TraceName") or "").strip()]
    dupes = {n for n in names if names.count(n) > 1}
    if dupes:
        raise RuntimeError(f"trace list has duplicate TraceNames: {sorted(dupes)}")
    cols = tracepath_columns(traces[0].keys())
    if not cols:
        raise RuntimeError("trace list missing TracePath columns: expected TracePath0, TracePath1, ...")
    return cols


def output_dir_for(exp_dir):
    """The default output directory of a list in <name>_s[/sub]: <name>_o[/sub] (limo.py always passes --out-dir)"""
    exp_dir = Path(exp_dir).resolve()
    for s_dir in (exp_dir, *exp_dir.parents):
        if s_dir.name.endswith("_s"):
            return s_dir.with_name(s_dir.name[:-2] + "_o") / exp_dir.relative_to(s_dir)
    raise RuntimeError(f"{exp_dir} is not in an experiment _s directory; pass the output directory explicitly")


def substitute(text, exp_dir, **names):
    """Expand the {root}, {exp_dir} and per-job placeholders of a list field."""
    return text.format(root=LIMO_ROOT, exp_dir=Path(exp_dir).resolve(), **names)


def add_slurm_args(parser, cpus_help="CPUs per job (default: 1)"):
    """The sbatch options shared by the create_jobs.py scripts."""
    g = parser.add_argument_group("slurm")
    g.add_argument("--partition", default="cpu_part", help="Slurm partition (default: cpu_part)")
    g.add_argument("--cpus", type=int, default=1, help=cpus_help)
    g.add_argument("--exclude-nodes", default="", help="Comma-separated node list passed to sbatch --exclude")
    g.add_argument("--sbatch-opts", default="",
                   help="Extra sbatch options for every job, e.g. '--account=A --mem=8G --time=2-00:00:00'")
    g.add_argument("--override", action="append", default=[], metavar="GLOBS=OPTS",
                   help="More sbatch options for the jobs (<trace>.<exp>) matching any of the comma-separated "
                        "globs, e.g. 'big_trace.*=--mem=32G'; after --sbatch-opts (sbatch keeps the last of a "
                        "repeated option); repeatable, all matching ones apply in order")
    g.add_argument("--array", action="store_true",
                   help="Write a jobfile that submits slurm job arrays, one per set of sbatch options, and "
                        "skips jobs that finished or are already queued (rerun it to relaunch failures)")
    g.add_argument("--array-name", default=None,
                   help="sbatch -J of the arrays (default: from the output directory)")


def _parse_overrides(specs):
    overrides = []
    for spec in specs:
        globs, sep, opts = spec.partition("=")
        globs = [g.strip() for g in globs.split(",") if g.strip()]
        if not sep or not globs or not opts.strip():
            raise SystemExit(f"--override {spec!r}: expected GLOBS=OPTS")
        overrides.append((globs, opts.strip()))
    return overrides


def sbatch_options(args, job, overrides):
    """The sbatch options of one job: partition, CPUs, --exclude-nodes, --sbatch-opts, then
    every matching --override."""
    opts = f"-p {args.partition} --mincpus={args.cpus} -c {args.cpus}"
    if args.exclude_nodes:
        opts += f" --exclude={args.exclude_nodes}"
    if args.sbatch_opts.strip():
        opts += " " + args.sbatch_opts.strip()
    for globs, extra in overrides:
        if any(fnmatch.fnmatchcase(job, g) for g in globs):
            opts += " " + extra
    return opts


def default_array_name(out_dir):
    """<name>_o -> <name>, <name>_o/scarab -> <name>-scarab"""
    out_dir = Path(out_dir)
    for o_dir in (out_dir, *out_dir.parents):
        if o_dir.name.endswith("_o"):
            rest = out_dir.relative_to(o_dir).parts
            return "-".join((o_dir.name[:-2], *rest))
    return out_dir.name


def write_jobs(path, jobs, out_dir, probe, args):
    """Write the jobfile for jobs, a list of (job name, command run in out_dir), with the
    sbatch options of args (add_slurm_args). probe is the output, relative to out_dir, that
    marks a finished job, with {job} for the job name. Returns the number of jobs per set
    of sbatch options."""
    overrides = _parse_overrides(args.override)
    used = [0] * len(overrides)
    classes = {}
    entries = []
    for job, command in jobs:
        opts = sbatch_options(args, job, overrides)
        for i, (globs, _) in enumerate(overrides):
            used[i] += any(fnmatch.fnmatchcase(job, g) for g in globs)
        cls = classes.setdefault(opts, len(classes))
        entries.append((job, cls, command))
    for (globs, extra), n in zip(overrides, used):
        if not n:
            print(f"Warning: --override {','.join(globs)}={extra} matches no job")
    if args.array:
        write_array_jobfile(path, entries, {c: o for o, c in classes.items()}, out_dir, probe,
                            args.array_name or default_array_name(out_dir))
    else:
        by_cls = {c: o for o, c in classes.items()}
        write_jobfile(path, [f"sbatch {by_cls[cls]} -D {out_dir} -J {job} -e {job}.err -o {job}.out {command}"
                             for job, cls, command in entries], out_dir)
    counts = {}
    for _, cls, _ in entries:
        counts[cls] = counts.get(cls, 0) + 1
    return {opts: counts.get(cls, 0) for opts, cls in classes.items()}


def write_jobfile(path, commands, out_dir):
    """Write the throttled submission script for the given sbatch lines, which run in
    out_dir (created when the script runs, as sbatch -D needs it to exist)."""
    path = Path(path)
    path.parent.mkdir(parents=True, exist_ok=True)
    with open(path, "w") as f:
        f.write(SCRIPT_PREAMBLE.replace("set -e\n", f"set -e\n\nmkdir -p {out_dir}\n", 1))
        f.write("\n".join(commands) + "\n")
        f.write(SCRIPT_EPILOGUE)
    path.chmod(0o755)


_JOB_NAME_RE = re.compile(r"-J\s+(\S+)")


def jobfile_commands(path):
    """(job name, sbatch command) for every job in a jobfile."""
    jobs = []
    with open(path) as f:
        for raw in f:
            line = raw.strip()
            if line.startswith("sbatch "):
                m = _JOB_NAME_RE.search(line)
                if m:
                    jobs.append((m.group(1), line))
    return jobs


ARRAY_TASK = LIMO_ROOT / "scripts" / "array_task.sh"
ARRAY_MARKER = "# limo array jobfile v1"

# The --array jobfile. @NAME@ placeholders are filled in by write_array_jobfile; the
# CLASSES and TASKS heredocs hold "<class>\t<sbatch options>" and "<job>\t<class>\t<command>".
ARRAY_JOBFILE = r"""#!/usr/bin/env bash
@MARKER@
# Generated by a create_jobs.py --array; regenerate rather than edit.
#
# Submits the jobs in TASKS below, in that order, as slurm job arrays, one array per set of
# sbatch options (CLASSES), skipping every job whose output (PROBE, in OUT_DIR) exists and every job
# still queued from an earlier run of a jobfile for OUT_DIR. So it can be rerun at any
# time, and that relaunches whatever failed. Each array task runs scripts/array_task.sh,
# which runs the job's command in OUT_DIR with its stdout and stderr in <job>.out and
# <job>.err; slurm's own log goes to OUT_DIR/slurm/<array id>_<task>.log. The task list
# of every array is OUT_DIR/slurm/<name>.<stamp>.<n>.tsv, also its sbatch --comment.
#
# Environment: SLURM_USERNAME (default $USER) is whose queue is counted; JOB_LIMIT (default
# 800) caps that user's queued jobs, all projects and
# array tasks one by one; MAX_ARRAY (default 1000) caps the tasks of one array;
# DRY_RUN=1 lists what would be submitted.
set -euo pipefail

OUT_DIR=@OUT_DIR@
ARRAY_NAME=@ARRAY_NAME@
PROBE='@PROBE@'
TASK_SCRIPT=@TASK_SCRIPT@
SLURM_USERNAME="${SLURM_USERNAME:-${USER}}"
JOB_LIMIT="${JOB_LIMIT:-800}"
MAX_ARRAY="${MAX_ARRAY:-1000}"
DRY_RUN="${DRY_RUN:-0}"

mkdir -p "$OUT_DIR/slurm"
cd "$OUT_DIR"

# The user's queued jobs, array tasks one by one; a failed squeue reads as a full queue
total_jobs() {
  local q
  q=$(squeue -h -r -u "$SLURM_USERNAME" -o '%i') || { echo "$JOB_LIMIT"; return; }
  [[ -z "$q" ]] && echo 0 || wc -l <<< "$q"
}

declare -A OPTS=()
while IFS=$'\t' read -r cls opts; do
  [[ -n "$cls" ]] && OPTS[$cls]=$opts
done <<'CLASSES'
@CLASSES@
CLASSES

# Jobs already queued: an array submitted from here has its task list as its comment,
# and each of its queued tasks is that list's line of the same number
queue=$(squeue -h -r -u "$SLURM_USERNAME" -o '%k|%K')
declare -A QUEUED=() LINE=() LOADED=()
while IFS='|' read -r list idx; do
  [[ "$list" == "$OUT_DIR/slurm/"*.tsv && "$idx" =~ ^[0-9]+$ && -f "$list" ]] || continue
  if [[ -z "${LOADED[$list]:-}" ]]; then
    LOADED[$list]=1
    n=0
    while IFS=$'\t' read -r job _; do n=$((n + 1)); LINE["$list:$n"]=$job; done < "$list"
  fi
  job=${LINE["$list:$idx"]:-}
  [[ -n "$job" ]] && QUEUED[$job]=1
done <<< "$queue"

# The jobs to submit, in order, with their classes (indexed arrays only append, while adding to
# one string per class copied it every time: minutes for 60,000 jobs)
PEND_CLS=() PEND_LINE=()
total=0 done_=0 queued=0
while IFS=$'\t' read -r job cls cmd; do
  [[ -n "$job" ]] || continue
  total=$((total + 1))
  if [[ -e "${PROBE//'{job}'/$job}" ]]; then done_=$((done_ + 1)); continue; fi
  if [[ -n "${QUEUED[$job]:-}" ]]; then queued=$((queued + 1)); continue; fi
  PEND_CLS+=("$cls"); PEND_LINE+=("$job"$'\t'"$cmd")
done <<'TASKS'
@TASKS@
TASKS
echo "[$(date)] $total jobs: $done_ finished ($PROBE), $queued queued, $((total - done_ - queued)) to submit"

# In TASKS order: each round takes the next jobs the queue has room for (all of them with DRY_RUN=1)
# and submits one array per class among them, the classes in the order they first appear (at most
# MAX_ARRAY tasks an array). So jobs of different classes still go in TASKS order.
stamp=$(date +%Y%m%d-%H%M%S)
arrays=0 submitted=0 start=0 npend=${#PEND_LINE[@]}
while (( start < npend )); do
  take=$(( npend - start ))
  if [[ "$DRY_RUN" != 1 ]]; then
    room=$(( JOB_LIMIT - $(total_jobs) ))
    if (( room <= 0 )); then
      echo "[$(date)] queue full (>= $JOB_LIMIT jobs), waiting 60 s"
      sleep 60
      continue
    fi
    (( take > room )) && take=$room
  fi
  order=()
  unset seen; declare -A seen=()
  for (( k = start; k < start + take; k++ )); do
    [[ -n "${seen[${PEND_CLS[k]}]:-}" ]] || { seen[${PEND_CLS[k]}]=1; order+=("${PEND_CLS[k]}"); }
  done
  for cls in "${order[@]}"; do
    lines=()
    for (( k = start; k < start + take; k++ )); do [[ "${PEND_CLS[k]}" == "$cls" ]] && lines+=("${PEND_LINE[k]}"); done
    i=0
    while (( i < ${#lines[@]} )); do
      n=$(( ${#lines[@]} - i ))
      (( n > MAX_ARRAY )) && n=$MAX_ARRAY
      arrays=$((arrays + 1))
      list="$OUT_DIR/slurm/$ARRAY_NAME.$stamp.$arrays.tsv"
      echo "[$(date)] array $arrays: $n jobs with '${OPTS[$cls]}', $list"
      if [[ "$DRY_RUN" == 1 ]]; then
        for (( k = i; k < i + n && k < i + 3; k++ )); do echo "  ${lines[k]%%$'\t'*}"; done
        (( n > 3 )) && echo "  ..."
      else
        printf '%s\n' "${lines[@]:i:n}" > "$list"
        tries=0
        # shellcheck disable=SC2086 # the class options are split into words on purpose
        until sbatch ${OPTS[$cls]} -D "$OUT_DIR" -J "$ARRAY_NAME" --comment="$list" --array="1-$n" \
            -o "$OUT_DIR/slurm/%A_%a.log" --export="ALL,TASKS=$list,OUT_DIR=$OUT_DIR,PROBE=$PROBE" "$TASK_SCRIPT"; do
          tries=$((tries + 1))
          (( tries >= 10 )) && { echo "[$(date)] sbatch failed $tries times, giving up" >&2; exit 1; }
          echo "[$(date)] sbatch failed, retrying in 30 s"
          sleep 30
        done
      fi
      i=$((i + n)) submitted=$((submitted + n))
    done
  done
  start=$(( start + take ))
done
echo "[$(date)] done: $submitted jobs in $arrays array(s)"
"""


def write_array_jobfile(path, entries, classes, out_dir, probe, array_name):
    """Write the --array jobfile (ARRAY_JOBFILE): entries are (job, class, command), classes
    maps a class to its sbatch options."""
    for job, cls, command in entries:
        if re.search(r"[\t\n|]", job) or re.search(r"[\t\n]", command):
            raise RuntimeError(f"job {job!r}: names and commands of array jobs cannot contain tabs or newlines")
        if command.strip() in ("TASKS", "CLASSES"):
            raise RuntimeError(f"job {job!r}: command clashes with the heredoc delimiters")
    for field in (str(out_dir), probe, array_name):
        if re.search(r"[\s'\",|]", field):
            raise RuntimeError(f"{field!r}: no spaces, quotes, commas or | in the output directory, probe or name")
    text = ARRAY_JOBFILE
    for key, value in (("MARKER", ARRAY_MARKER), ("OUT_DIR", str(out_dir)), ("ARRAY_NAME", array_name),
                       ("PROBE", probe), ("TASK_SCRIPT", str(ARRAY_TASK)),
                       ("CLASSES", "\n".join(f"{c}\t{o}" for c, o in sorted(classes.items()))),
                       ("TASKS", "\n".join(f"{j}\t{c}\t{cmd}" for j, c, cmd in entries))):
        text = text.replace(f"@{key}@", value)
    path = Path(path)
    path.parent.mkdir(parents=True, exist_ok=True)
    path.write_text(text)
    path.chmod(0o755)


def read_array_jobfile(path):
    """The parts of an --array jobfile: dict(out_dir, array_name, probe, classes, entries), or
    None if path is a per-job jobfile."""
    text = Path(path).read_text()
    if ARRAY_MARKER not in text.splitlines()[1:2]:
        return None
    var = lambda name: re.search(rf"^{name}='?([^'\n]*)'?$", text, re.M).group(1)
    block = lambda name: re.search(rf"<<'{name}'\n(.*?)^{name}$", text, re.M | re.S).group(1).splitlines()
    classes = dict(line.split("\t", 1) for line in block("CLASSES") if line)
    entries = [tuple(line.split("\t", 2)) for line in block("TASKS") if line]
    return dict(out_dir=var("OUT_DIR"), array_name=var("ARRAY_NAME"), probe=var("PROBE"),
                classes={int(c): o for c, o in classes.items()},
                entries=[(j, int(c), cmd) for j, c, cmd in entries])
