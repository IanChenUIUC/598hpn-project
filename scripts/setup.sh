#!/usr/bin/env bash
# Prepares CloudLab nodes for scripts/matrix.sh. Run on the first node:
#   setup.sh RUN HOSTS [STEP...]
# HOSTS is comma-separated, this node first; STEPs default to all of
#   keys       CloudLab's experiment key (geni-get key) as every node's ssh key, so
#              nodes reach each other without the agent of the first login, which
#              must be made with ssh -A
#   install   image/setup-ubuntu24.sh on every node, and ownership of REPO and DATA
#   build      submodules and PageRank apps on every node (Ligra on this node only)
#   download   GRAPHS into DATA/raw on this node, copied to the others
#   convert    every node converts each graph to DATA/inputs/NAME.{bin,sgr},
#              this node also to Ligra's format
#   settings   RUN/settings
# Writes RUN/setup.log ("STEP seconds" per step) and RUN/HOST.log per node.
#
# Environment: REPO (/local/repository), DATA (/mydata), GRAPHS (space-separated
# NAME=URL of graph-tool .gt.zst files, as Netzschleuder serves them).
set -euo pipefail

REPO=${REPO:-/local/repository}
DATA=${DATA:-/mydata}
GRAPHS=${GRAPHS:-"orkut=https://networks.skewed.de/net/soc_net_comms/files/orkut.gt.zst
friendster=https://networks.skewed.de/net/soc_net_comms/files/friendster.gt.zst
twitter=https://networks.skewed.de/net/twitter_2009/files/twitter_2009.gt.zst"}
BASELINE=$REPO/experiments/baseline
SSH=(-o StrictHostKeyChecking=accept-new)

# per-node work, run through `setup.sh --here FUNCTION [ARG...]`

keys_here() {
  mkdir -p ~/.ssh
  chmod 700 ~/.ssh
  geni-get key > ~/.ssh/id_rsa
  chmod 600 ~/.ssh/id_rsa
  ssh-keygen -y -f ~/.ssh/id_rsa > ~/.ssh/id_rsa.pub
  grep -qxFf ~/.ssh/id_rsa.pub ~/.ssh/authorized_keys2 2> /dev/null ||
    cat ~/.ssh/id_rsa.pub >> ~/.ssh/authorized_keys2
  # mpirun may have one node start the processes on another
  grep -qx "Host node\*" ~/.ssh/config 2> /dev/null ||
    printf "Host node*\n  StrictHostKeyChecking accept-new\n" >> ~/.ssh/config
}

install_here() {
  [[ -d /opt/ygm ]] || sudo bash "$REPO/image/setup-ubuntu24.sh"
  sudo mkdir -p "$DATA"
  sudo chown -R "$(id -un)" "$REPO" "$DATA"
}

build_here() {
  local ligra=$1
  git -C "$REPO" submodule update --init external/ligra external/Galois \
    external/format-conversion
  cd "$BASELINE"
  uv sync -q
  uv run access.py build pagerank -s delegation
  uv run access.py build pagerank -s direct
  uv run galois.py build pagerank
  if ((ligra)); then
    uv run ligra.py build pagerank
  fi
}

convert_here() {
  local ligra=$1 name url raw csr input
  cd "$BASELINE"
  export LD_LIBRARY_PATH
  LD_LIBRARY_PATH=$(uv run python -c "import pyarrow; print(pyarrow.get_library_dirs()[0])")
  mkdir -p "$DATA/csr" "$DATA/inputs"
  for graph in $GRAPHS; do
    name=${graph%%=*} url=${graph#*=}
    raw=$DATA/raw/$(basename "$url")
    csr=$DATA/csr/$name
    input=$DATA/inputs/$name
    timed "csr $name" uv run convert.py gt "$raw" "$csr" -t "$(nproc)"
    timed "gbbs $name" uv run convert.py gbbs "$csr" "$input"
    timed "galois $name" uv run convert.py galois "$csr" "$input"
    if ((ligra)); then
      timed "ligra $name" uv run convert.py ligra "$csr" "$input"
    fi
  done
}

timed() {
  local start=$SECONDS
  "${@:2}"
  echo "$(hostname -s) $1 $((SECONDS - start))" >&2
}

if [[ ${1:-} == --here ]]; then
  "${@:2}"
  exit
fi

# orchestration, on the first node

run=$1
IFS=, read -ra hosts <<< "$2"
steps=("${@:3}")
((${#steps[@]})) || steps=(keys install build download convert settings)
mkdir -p "$run"
run=$(cd "$run" && pwd)

# on HOST FUNCTION [ARG...]: FUNCTION of this script on HOST
on() {
  local host=$1 env
  env=$(printf 'REPO=%q DATA=%q GRAPHS=%q' "$REPO" "$DATA" "$GRAPHS")
  if [[ $host == localhost || $host == "$(hostname -s)" ]]; then
    env REPO="$REPO" DATA="$DATA" GRAPHS="$GRAPHS" bash "$0" --here "${@:2}"
  else
    ssh -n "${SSH[@]}" "$host" \
      "$env bash $(printf '%q' "$REPO/scripts/setup.sh") --here ${*:2}"
  fi
}

# everywhere FUNCTION: FUNCTION on every host at once, with ARG 1 on the first host
# and 0 on the others; fails if any host fails
everywhere() {
  local pids=() i bad=0
  for i in "${!hosts[@]}"; do
    on "${hosts[i]}" "$1" $((i == 0)) >> "$run/${hosts[i]}.log" 2>&1 &
    pids+=($!)
  done
  for i in "${!pids[@]}"; do
    wait "${pids[i]}" || { echo "$1 failed on ${hosts[i]}" >&2; bad=1; }
  done
  return $bad
}

download() {
  local graph url raw pids=() host
  mkdir -p "$DATA/raw"
  for graph in $GRAPHS; do
    url=${graph#*=}
    raw=$DATA/raw/$(basename "$url")
    if [[ ! -e $raw ]]; then
      curl -fL --retry 3 -o "$raw.part" "$url"
      mv "$raw.part" "$raw"
    fi
  done
  for host in "${hosts[@]:1}"; do
    { ssh "${SSH[@]}" "$host" mkdir -p "$DATA/raw" && scp "${SSH[@]}" -q "$DATA"/raw/* "$host:$DATA/raw/"; } &
    pids+=($!)
  done
  for pid in "${pids[@]}"; do wait "$pid"; done
}

settings() {
  {
    for host in "${hosts[@]}"; do ssh -n "${SSH[@]}" "$host" hostname -f 2>&1 || echo "$host unreachable"; done
    git -C "$REPO" rev-parse HEAD
    git -C "$REPO" submodule status
    lscpu
    free -g
    df -h "$DATA"
    ibv_devinfo -v || true
    ucx_info -v || true
    ucx_info -d | grep -E 'Transport|Device' || true
  } > "$run/settings" 2>&1
}

for step in "${steps[@]}"; do
  start=$SECONDS
  case $step in
    keys | install | build | convert) everywhere "${step}_here" ;;
    download | settings) $step >> "$run/${hosts[0]}.log" 2>&1 ;;
    *) echo "unknown step $step" >&2; exit 1 ;;
  esac
  echo "$step $((SECONDS - start))" >> "$run/setup.log"
done
