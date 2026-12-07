#!/usr/bin/env bash
# Runs PageRank on one graph at each machine count, on the first node after
# scripts/setup.sh:
#   matrix.sh RUN GRAPH HOSTS COUNT...
# GRAPH names DATA/inputs/GRAPH.*; HOSTS is comma-separated, this node first. Each
# COUNT runs on the first COUNT hosts, in order:
#   galois       D-Galois, one rank per machine with PER threads
#   delegation   ours, PER ranks per machine, -k 64
#   direct       ours, PER ranks per machine, -k 64
#   ligra        this node, at COUNT 1 only
# each one run of 5 iterations (-rounds 0), into RUN/GRAPH-SYSTEM-mCOUNT.log, and a
# "GRAPH SYSTEM mCOUNT exit=STATUS SECONDS" line to stdout and RUN/matrix.log.
#
# Environment: REPO (/local/repository), DATA (/mydata), PER (16) ranks per machine.
# A host named k times runs k pretend machines on it.
set -uo pipefail

REPO=${REPO:-/local/repository}
DATA=${DATA:-/mydata}
PER=${PER:-16}
ITERATIONS=5
# MPI (delegation, D-Galois) over UCX on InfiniBand: Ubuntu's
# openmpi-mca-params.conf turns pml ucx off, and pml_ucx_devices defaults to mlx*
export OMPI_MCA_pml=ucx OMPI_MCA_pml_ucx_devices=any

run=$1 graph=$2
IFS=, read -ra hosts <<< "$3"
counts=("${@:4}")
input=$DATA/inputs/$graph
mkdir -p "$run"
run=$(cd "$run" && pwd)
cd "$REPO/experiments/baseline"

# one SYSTEM COUNT CMD...: CMD into its log, then its summary line
one() {
  local start=$SECONDS status
  "${@:3}" > "$run/$graph-$1-m$2.log" 2>&1
  status=$?
  echo "$graph $1 m$2 exit=$status $((SECONDS - start))" | tee -a "$run/matrix.log"
}

for m in "${counts[@]}"; do
  if ((m > ${#hosts[@]})); then
    echo "$m machines but only ${#hosts[@]} hosts" >&2
    exit 1
  fi
  some=("${hosts[@]:0:m}")
  list=$(IFS=,; echo "${some[*]}")
  pretend=()
  if (($(printf '%s\n' "${some[@]}" | sort -u | wc -l) < m)); then
    pretend=(-m "$PER")
  fi

  one galois "$m" uv run galois.py run pagerank "$input.sgr" --hosts "$list" -t "$PER" \
    -r 0 -- -exec=Sync -maxIterations=$ITERATIONS -tolerance=0
  for strategy in delegation direct; do
    one "$strategy" "$m" uv run access.py run pagerank "$input.bin" -s "$strategy" \
      -n $((m * PER)) --hosts "$list" "${pretend[@]}" -k 64 -r 0 -- -maxiters $ITERATIONS
  done
  if ((m == 1)); then
    one ligra 1 uv run ligra.py run pagerank "$input" -r 0 -- -maxiters $ITERATIONS
  fi
done
