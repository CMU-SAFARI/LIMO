#!/bin/bash
# usage: wrapper.sh <champsim executable> "<arguments>"
# Run by each slurm job, in the experiment's _o directory.

echo "Original cmd-> $1 $2"
$1 $2
