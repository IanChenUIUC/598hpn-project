#!/usr/bin/env bash
# Builds the bench binaries and runs test 2 for each backend and compute time,
# interleaved. Run from experiments/microbench inside the sandbox.
set -euo pipefail

REPS=${REPS:-5}
TASKS=${TASKS:-2000000}
FLAGS=(-std=c++17 -O3 -march=native -DNDEBUG -pthread)

declare -A DEFINE=([tbb]=BACKEND_TBB [spin]=BACKEND_SPIN)
BACKENDS=(tbb spin)
COMPUTE_NS=(500 1000 2000)

for b in "${BACKENDS[@]}"; do
  g++ "${FLAGS[@]}" "-D${DEFINE[$b]}" bench.cc -o "build/bench_$b" -lboost_fiber -lboost_context -ltbb
done

for ((rep = 0; rep < REPS; rep++)); do
  for c in "${COMPUTE_NS[@]}"; do
    for b in "${BACKENDS[@]}"; do
      echo "== backend $b c $c rep $rep"
      timeout 60 "build/bench_$b" test2 "$c" "$TASKS"
    done
  done
done
