#!/usr/bin/env bash
set -euo pipefail

export DEBIAN_FRONTEND=noninteractive
apt-get update
apt-get install -y \
    build-essential cmake git curl ca-certificates pkg-config \
    libboost-all-dev llvm-dev libzstd-dev libfmt-dev libnuma-dev \
    openmpi-bin libopenmpi-dev \
    libucx-dev ucx-utils rdma-core ibverbs-utils perftest \
    libcereal-dev libspdlog-dev libhwloc-dev \
    libgflags-dev libgoogle-glog-dev \
    numactl time tmux htop clangd gdb
apt-get clean

curl -LsSf https://astral.sh/uv/install.sh | env UV_INSTALL_DIR=/usr/local/bin sh

git clone --depth 1 --branch 1.23 https://github.com/sandialabs/qthreads.git /opt/qthreads-src
cmake -S /opt/qthreads-src -B /opt/qthreads-build -DCMAKE_BUILD_TYPE=Release \
    -DQTHREADS_SCHEDULER=sherwood -DQTHREADS_TOPOLOGY=binders \
    -DCMAKE_INSTALL_PREFIX=/usr/local
cmake --build /opt/qthreads-build -j4
cmake --install /opt/qthreads-build
ldconfig
rm -rf /opt/qthreads-src /opt/qthreads-build

git clone --depth 1 --branch v0.9 https://github.com/LLNL/ygm.git /opt/ygm
