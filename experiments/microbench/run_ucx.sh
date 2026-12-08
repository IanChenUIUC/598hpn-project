#!/usr/bin/env bash
# Builds ucx_check and runs it on three MPI ranks.
# Usage: run_ucx.sh <pml default|ucx> <width 32|64> <mode atomic|racy> <increments_per_rank>
# Run from experiments/microbench inside the sandbox.
set -euo pipefail

if [[ ! build/ucx_check -nt ucx_check.cc ]]; then
  # shellcheck disable=SC2046
  mpicxx -std=c++20 -O2 -pthread ucx_check.cc -o build/ucx_check $(pkg-config --cflags --libs ucx)
fi

pml=$1
shift
case "$pml" in
  default) pml_flags=() ;;
  ucx) pml_flags=(--mca pml ucx --mca pml_ucx_tls any --mca pml_ucx_devices any) ;;
  *) echo "pml must be default or ucx" >&2; exit 2 ;;
esac

timeout 60 mpirun --bind-to none "${pml_flags[@]}" -n 3 build/ucx_check "$@"
