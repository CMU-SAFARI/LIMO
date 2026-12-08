"""Slurm settings: the only file you may need to edit (README.md, "Running Experiments").

Every simulation is one single-CPU job, submitted with these settings; it gets the partition's default time limit
unless SBATCH_OPTIONS sets --time. The defaults are the SAFARI cluster's.
"""
PARTITION = "cpu_part"  # sbatch --partition of every job
SBATCH_OPTIONS = ""     # any other sbatch options for every job, e.g. "--account=myaccount --time=2-00:00:00"
