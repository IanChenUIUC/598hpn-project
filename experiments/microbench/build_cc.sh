#!/usr/bin/env bash
# Builds GBBS connected components against a parlay scheduler.
# Usage: build_cc.sh default|qthreads
# Run from experiments/microbench inside the sandbox.
set -euo pipefail

ROOT=../..
GBBS=$ROOT/external/gbbs
PARLAY=$ROOT/external/parlaylib/include
FLAGS=(-std=c++17 -march=native -mcx16 -O3 -DNDEBUG -DGBBSLONG -DAMORTIZEDPD -DUSEMALLOC -pthread)
SOURCES=(
  gbbs/graph_io.cc
  gbbs/io.cc
  gbbs/encodings/byte.cc
  gbbs/encodings/byte_pd.cc
  gbbs/encodings/byte_pd_amortized.cc
  gbbs/helpers/parse_command_line.cc
  benchmarks/Connectivity/common.cc
  benchmarks/Connectivity/connectit.cc
)

case "$1" in
  default)
    INCLUDE=$PARLAY
    EXTRA=()
    LIBS=()
    ;;
  qthreads)
    INCLUDE=build/parlay-overlay/qthreads
    mkdir -p "$INCLUDE"
    cp -rT "$PARLAY/parlay" "$INCLUDE/parlay"
    cp parlay_qthreads.h "$INCLUDE/parlay/internal/scheduler_plugins/tbb.h"
    EXTRA=(-DPARLAY_TBB)
    LIBS=(-lqthread)
    ;;
  *)
    echo "usage: $0 default|qthreads" >&2
    exit 2
    ;;
esac

paths=()
for s in "${SOURCES[@]}"; do paths+=("$GBBS/$s"); done

g++ "${FLAGS[@]}" "${EXTRA[@]}" -I "$GBBS" -I "$INCLUDE" \
  "$ROOT/experiments/drivers/apps/gbbs/cc.cc" "${paths[@]}" \
  -o "build/cc_$1" "${LIBS[@]}"
