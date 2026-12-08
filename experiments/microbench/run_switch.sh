#!/usr/bin/env bash
# Builds switch_cost and runs both modes, interleaved.
# Run from experiments/microbench inside the sandbox.
set -euo pipefail

REPS=${REPS:-5}
CONTEXT_ROUNDS=${CONTEXT_ROUNDS:-50000000}
TBB_ROUNDS=${TBB_ROUNDS:-2000000}
QTHREADS_ROUNDS=${QTHREADS_ROUNDS:-10000000}

g++ -std=c++17 -O3 -march=native -DNDEBUG -pthread switch_cost.cc -o build/switch_cost \
  -lboost_context -ltbb -lqthread

for ((rep = 0; rep < REPS; rep++)); do
  echo "== mode context rep $rep"
  timeout 60 build/switch_cost context "$CONTEXT_ROUNDS"
  echo "== mode tbb rep $rep"
  timeout 60 build/switch_cost tbb "$TBB_ROUNDS"
  echo "== mode qthreads rep $rep"
  timeout 60 build/switch_cost qthreads "$QTHREADS_ROUNDS"
done
