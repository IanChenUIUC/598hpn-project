#!/usr/bin/env bash
# Builds local_poll and runs it for each compute time.
# Run from experiments/microbench inside the sandbox.
set -euo pipefail

REPS=${REPS:-5}
TASKS=${TASKS:-2000000}
COMPUTE_NS=(500 1000 2000)

g++ -std=c++17 -O3 -march=native -DNDEBUG -pthread local_poll.cc -o build/local_poll -lqthread

for ((rep = 0; rep < REPS; rep++)); do
  for c in "${COMPUTE_NS[@]}"; do
    echo "== c $c rep $rep"
    timeout 60 build/local_poll "$c" "$TASKS"
  done
done
