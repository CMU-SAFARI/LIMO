"""Everything scripts/limo.py needs, gathered from these files:

  slurm.py       Slurm settings: edit them for your cluster
  traces.py      where the traces are, and each trace's file
  workloads.py   each figure's workloads: the 1-core traces and the 4-core mixes
  simulators.py  the executables, the options of each configuration, and the metrics collected from every run
  tuners.py      the online tuners' settings (LIMO is the spsa tuner)
  figures.py     the figures: their rows, reference, metric, groups and plots, and where results go
"""
from .slurm import *  # noqa: F401,F403
from .traces import *  # noqa: F401,F403
from .workloads import *  # noqa: F401,F403
from .simulators import *  # noqa: F401,F403
from .tuners import *  # noqa: F401,F403
from .figures import *  # noqa: F401,F403
