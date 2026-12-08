#!/usr/bin/env python3
"""Aggregate Scarab batch results into a CSV.

Each job's results live in <results_dir>/<TraceName>.<ExpName>/ as Scarab
stat files (core.stat.0.out, memory.stat.0.out, ramulator.stat.out, ...).
Metrics are defined in an mfile: direct extractions `name = <file>:<STAT>[:pct]`
and derived expressions over previously defined metrics (`ipc = insts/cycles`).
Output columns: Trace, Exp, <metrics...>, Filter. Filter=1 only if every
experiment for that trace produced all metrics.
"""

from __future__ import annotations

import argparse
import ast
import csv
import re
import sys
from concurrent.futures import ThreadPoolExecutor, as_completed
from dataclasses import dataclass, field
from pathlib import Path
from typing import Any, Dict, Iterable, List, Sequence, Set, Tuple

sys.path.insert(0, str(Path(__file__).resolve().parent.parent))
from slurm_common import output_dir_for

SUCCESS_MARKER = "job.success"

# Same pattern as bin/scarab_globals/scarab_stats.py: groups are
# (name, interval_count, interval_pct, cumulative_count, cumulative_pct)
_STAT_LINE_RE = re.compile(
    r"^([^\s]+)\s+([0-9.]+)\s+([0-9.nan-]+)?[%]?\s+([0-9.]+)\s+([0-9.nan-]+)?[%]?"
)
# ramulator.stat.out: leading whitespace, single value, trailing '# comment'
_RAMULATOR_LINE_RE = re.compile(r"^\s*(ramulator\.\S+)\s+(-?(?:[0-9.eE+-]+|nan))")


@dataclass
class Metric:
    name: str
    stat_file: str | None = None
    stat_name: str | None = None
    use_pct: bool = False
    expression: str | None = None
    dependencies: List[str] = field(default_factory=list)


@dataclass
class Experiment:
    name: str


@dataclass
class Trace:
    name: str


def read_csv_ignore_hash_comments(csv_path: Path, label: str) -> List[Dict[str, str]]:
    kept_lines: List[str] = []
    with csv_path.open(newline="") as f:
        for line in f:
            if not line.strip():
                continue
            if line.lstrip().startswith("#"):
                continue
            kept_lines.append(line)
    reader = csv.DictReader(kept_lines)
    rows = list(reader)
    if not rows:
        raise ValueError(f"No rows found in {label} file {csv_path}")
    return rows


def extract_expression_dependencies(expr: str) -> List[str]:
    try:
        tree = ast.parse(expr, mode="eval")
    except SyntaxError as exc:
        raise ValueError(f"Invalid derived metric expression '{expr}'") from exc

    allowed_nodes = (
        ast.Expression,
        ast.BinOp,
        ast.UnaryOp,
        ast.Name,
        ast.Load,
        ast.Add,
        ast.Sub,
        ast.Mult,
        ast.Div,
        ast.Pow,
        ast.Mod,
        ast.FloorDiv,
        ast.USub,
        ast.UAdd,
        ast.Constant,
    )

    for node in ast.walk(tree):
        if isinstance(node, ast.Call):
            raise ValueError(f"Function calls are not allowed in derived metric expression '{expr}'")
        if not isinstance(node, allowed_nodes):
            raise ValueError(f"Unsupported syntax in derived metric expression '{expr}'")

    names: Set[str] = {n.id for n in ast.walk(tree) if isinstance(n, ast.Name)}
    return sorted(names)


def parse_metrics(path: Path) -> List[Metric]:
    metrics: List[Metric] = []
    defined: Set[str] = set()
    with path.open() as fh:
        for raw_line in fh:
            line = raw_line.strip()
            if not line or line.startswith("#"):
                continue
            if "=" not in line:
                raise ValueError(f"Invalid metric line: {line}")
            name, expr = line.split("=", 1)
            metric_name = name.strip()
            expression = expr.strip()
            if ":" in expression:
                parts = [p.strip() for p in expression.split(":")]
                if len(parts) == 2:
                    stat_file, stat_name = parts
                    use_pct = False
                elif len(parts) == 3 and parts[2] == "pct":
                    stat_file, stat_name = parts[0], parts[1]
                    use_pct = True
                else:
                    raise ValueError(
                        f"Invalid direct metric '{line}': expected <file>:<STAT>[:pct]"
                    )
                metrics.append(
                    Metric(name=metric_name, stat_file=stat_file, stat_name=stat_name, use_pct=use_pct)
                )
            else:
                dependencies = extract_expression_dependencies(expression)
                undefined = [dep for dep in dependencies if dep not in defined]
                if undefined:
                    missing = ", ".join(undefined)
                    raise ValueError(
                        f"Derived metric '{metric_name}' references undefined metrics: {missing}"
                    )
                metrics.append(
                    Metric(name=metric_name, expression=expression, dependencies=dependencies)
                )
            defined.add(metric_name)
    return metrics


def parse_experiments(path: Path) -> List[Experiment]:
    rows = read_csv_ignore_hash_comments(path, "experiments")
    if "ExpName" not in rows[0]:
        raise ValueError("Experiment CSV must contain an 'ExpName' column")
    experiments = [
        Experiment(name=(row.get("ExpName") or "").strip())
        for row in rows
        if (row.get("ExpName") or "").strip()
    ]
    if not experiments:
        raise ValueError(f"No valid experiments found in {path}")
    return experiments


def parse_traces(path: Path) -> List[Trace]:
    rows = read_csv_ignore_hash_comments(path, "traces")
    if "TraceName" not in rows[0]:
        raise ValueError("Trace CSV must contain a 'TraceName' column")
    traces = [
        Trace(name=(row.get("TraceName") or "").strip())
        for row in rows
        if (row.get("TraceName") or "").strip()
    ]
    if not traces:
        raise ValueError(f"No valid traces found in {path}")
    return traces


def parse_stat_file(path: Path) -> Dict[str, Tuple[float, float | None]]:
    """Parse one Scarab stat file into {stat_name: (count, pct)}.

    Counts are the cumulative (reset-immune) column; pct the cumulative
    percentage, None if absent. ramulator.stat.out has a single value column.
    """
    stats: Dict[str, Tuple[float, float | None]] = {}
    with path.open() as fh:
        for line in fh:
            m = _RAMULATOR_LINE_RE.match(line)
            if m:
                stats[m.group(1)] = (float(m.group(2)), None)
                continue
            m = _STAT_LINE_RE.match(line)
            if m:
                pct = float(m.group(5)) if m.group(5) not in (None, "", "-") else None
                stats[m.group(1)] = (float(m.group(4)), pct)
    return stats


def load_job_stats(job_dir: Path, stat_files: Sequence[str]) -> Dict[str, Dict[str, Tuple[float, float | None]]]:
    """Load all stat files an mfile references for one job directory."""
    if not (job_dir / SUCCESS_MARKER).exists():
        raise FileNotFoundError(f"missing {SUCCESS_MARKER} in {job_dir}")
    loaded: Dict[str, Dict[str, Tuple[float, float | None]]] = {}
    for stat_file in stat_files:
        loaded[stat_file] = parse_stat_file(job_dir / stat_file)
    return loaded


def extract_metric_value(stats: Dict[str, Dict[str, Tuple[float, float | None]]], metric: Metric) -> float:
    count, pct = stats[metric.stat_file][metric.stat_name]
    if metric.use_pct:
        if pct is None:
            raise KeyError(f"{metric.stat_name} has no percentage column")
        return pct
    return count


def evaluate_expression(expression: str, context: Dict[str, float]) -> Any:
    code = compile(expression, "<metric>", "eval")
    return eval(code, {"__builtins__": {}}, context)


def format_trace_results(
    trace: Trace, exps: Sequence[Experiment], metrics: Sequence[Metric], results_dir: Path
) -> Iterable[str]:
    trace_name = trace.name
    stat_files = sorted({m.stat_file for m in metrics if m.stat_file})
    per_trace_result: Dict[str, str] = {}
    all_exps_passed = True
    for exp in exps:
        exp_name = exp.name
        job_dir = results_dir / f"{trace_name}.{exp_name}"
        metric_values: List[str] = []
        try:
            stats = load_job_stats(job_dir, stat_files)
        except OSError:
            all_exps_passed = False
            metric_values.extend("0" for _ in metrics)
        else:
            computed: Dict[str, float] = {}
            for metric in metrics:
                try:
                    if metric.stat_file is not None:
                        value = extract_metric_value(stats, metric)
                    else:
                        ctx = {dep: computed[dep] for dep in metric.dependencies}
                        value = evaluate_expression(metric.expression or "", ctx)
                    computed[metric.name] = value
                    metric_values.append(str(value))
                except (KeyError, IndexError, TypeError, ZeroDivisionError, ValueError):
                    all_exps_passed = False
                    computed[metric.name] = 0
                    metric_values.append("0")
        per_trace_result[exp_name] = ",".join(metric_values)
    for exp in exps:
        yield f"{trace_name},{exp.name},{per_trace_result[exp.name]},{int(all_exps_passed)}"


def main() -> None:
    parser = argparse.ArgumentParser(description="Aggregate metric rollups")
    parser.add_argument("--tlist", required=True, help="Trace list file")
    parser.add_argument("--exp", required=True, help="Experiment file")
    parser.add_argument("--mfile", required=True, help="Metrics file")
    parser.add_argument(
        "--results-dir",
        default=None,
        help="Directory containing TraceName.ExpName/ job directories (default: the experiment's _o directory)",
    )
    parser.add_argument(
        "--threads",
        type=int,
        default=1,
        help="Number of worker threads to use for per-trace processing (default: 1)",
    )
    args = parser.parse_args()

    traces = parse_traces(Path(args.tlist))
    experiments = parse_experiments(Path(args.exp))
    metrics = parse_metrics(Path(args.mfile))
    results_dir = Path(args.results_dir) if args.results_dir else output_dir_for(Path(args.exp).resolve().parent)
    threads = args.threads
    if threads <= 0:
        raise SystemExit("--threads must be >= 1")

    header_fields = ["Trace", "Exp", *(metric.name for metric in metrics), "Filter"]
    print(",".join(header_fields))
    if threads == 1:
        for trace in traces:
            for row in format_trace_results(trace, experiments, metrics, results_dir):
                print(row)
    else:
        def process_trace_task(idx: int, trace: Trace) -> tuple[int, List[str]]:
            rows = list(format_trace_results(trace, experiments, metrics, results_dir))
            return idx, rows

        with ThreadPoolExecutor(max_workers=threads) as pool:
            futures = [
                pool.submit(process_trace_task, idx, trace) for idx, trace in enumerate(traces)
            ]
            ordered_results: List[tuple[int, List[str]]] = []
            for fut in as_completed(futures):
                ordered_results.append(fut.result())
        for _, rows in sorted(ordered_results, key=lambda x: x[0]):
            for row in rows:
                print(row)


if __name__ == "__main__":
    main()
