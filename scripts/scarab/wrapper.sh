#!/bin/bash
# usage: wrapper.sh <simdir> "<full launch command>"
# Creates the per-job simulation directory, runs the launch command, and
# drops a job.success marker on clean exit (probed by the jobfile, scripts/limo.py and
# scripts/scarab/rollup_csv.py). Run by each slurm job, in the experiment's _o directory.

# scarab_paths.py honors $SIMDIR and would silently repoint the scarab binary
unset SIMDIR

echo "Original cmd-> $2 (simdir: $1)"
mkdir -p "$1"
eval "$2"
rc=$?
[ $rc -eq 0 ] && touch "$1/job.success"
exit $rc
