#!/usr/bin/env bash
# Builds the bench binaries and runs test 1 for each backend, interleaved.
# Run from experiments/microbench inside the sandbox.
set -euo pipefail

REPS=${REPS:-5}
FLAGS=(-std=c++17 -O3 -march=native -DNDEBUG -pthread)

declare -A DEFINE=([fiber]=BACKEND_FIBER [tbb]=BACKEND_TBB [spin]=BACKEND_SPIN [pthread]=BACKEND_PTHREAD)
declare -A ROUNDS=([fiber]=1000000 [tbb]=1000000 [spin]=1000000 [pthread]=200000)
BACKENDS=(fiber tbb spin pthread)

for b in "${BACKENDS[@]}"; do
  g++ "${FLAGS[@]}" "-D${DEFINE[$b]}" bench.cc -o "build/bench_$b" -lboost_fiber -lboost_context -ltbb
done

for ((rep = 0; rep < REPS; rep++)); do
  for b in "${BACKENDS[@]}"; do
    echo "== backend $b rep $rep"
    "build/bench_$b" test1 "${ROUNDS[$b]}"
  done
done
