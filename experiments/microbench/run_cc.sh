#!/usr/bin/env bash
# Runs GBBS connected components under parlay's default scheduler and under
# Qthreads, interleaved. Run from experiments/microbench inside the sandbox.
set -euo pipefail

REPS=${REPS:-5}
ROUNDS=${ROUNDS:-200}
GRAPH=${GRAPH:-build/inputs/hepph.bin}

for ((rep = 0; rep < REPS; rep++)); do
  echo "== scheduler default rep $rep"
  PARLAY_NUM_THREADS=5 timeout 120 taskset -c 1,3,6,8,10 build/cc_default -rounds "$ROUNDS" "$GRAPH"
  echo "== scheduler qthreads rep $rep"
  QT_CPUBIND=1:3:6:8:10 QT_STACK_SIZE=262144 timeout 120 build/cc_qthreads -rounds "$ROUNDS" "$GRAPH"
done
