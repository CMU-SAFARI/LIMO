#!/usr/bin/env bash
# One task of a slurm job array submitted by an --array jobfile (scripts/slurm_common.py).
# Line $SLURM_ARRAY_TASK_ID of $TASKS is "<job>\t<command>". The command runs in $OUT_DIR
# with its stdout and stderr in <job>.out and <job>.err, as a per-job sbatch -o/-e
# would; a job whose output ($PROBE, with {job} for the job name) already exists is
# skipped. This script's own output goes to slurm's log (OUT_DIR/slurm/<array>_<task>.log).
#
# Queued and running tasks read this file when they start: do not edit it while any are.

line=$(sed -n "${SLURM_ARRAY_TASK_ID}p" "${TASKS}")
job=${line%%$'\t'*}
cmd=${line#*$'\t'}
if [[ -z "${job}" || "${cmd}" == "${line}" ]]; then
  echo "no task ${SLURM_ARRAY_TASK_ID} in ${TASKS}" >&2
  exit 2
fi
cd "${OUT_DIR}" || exit 2

probe=${PROBE//'{job}'/${job}}
if [[ -e "${probe}" ]]; then
  echo "${job}: ${probe} exists, skipped"
  exit 0
fi

echo "[$(date)] ${job} on $(hostname), slurm job ${SLURM_ARRAY_JOB_ID}_${SLURM_ARRAY_TASK_ID} (${SLURM_JOB_ID})"
# The braces put bash's own report of a crashed command (e.g. "Segmentation fault") in
# <job>.err too
{ eval "${cmd}"; } > "${job}.out" 2> "${job}.err"
rc=$?
echo "[$(date)] ${job} exited with ${rc}"
exit ${rc}
