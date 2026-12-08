#!/usr/bin/env bash
# Builds ygm_per_worker and runs it on two MPI ranks with two workers each.
# Usage: run_ygm.sh <tasks_per_worker> <requests_per_task> <poll 1|0> <skew 1|0>
# Run from experiments/microbench inside the sandbox.
set -euo pipefail

if [[ ! build/ygm_per_worker -nt ygm_per_worker.cc ]]; then
  # shellcheck disable=SC2046
  mpicxx -std=c++20 -O2 -pthread -I /opt/ygm/include ygm_per_worker.cc -o build/ygm_per_worker \
    $(pkg-config --cflags --libs spdlog) -lqthread
fi

export QT_STACK_SIZE=262144
timeout 60 mpirun --bind-to none \
  -n 1 -x QT_CPUBIND=1:3 build/ygm_per_worker "$@" : \
  -n 1 -x QT_CPUBIND=6:8 build/ygm_per_worker "$@"
