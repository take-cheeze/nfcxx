#!/usr/bin/env bash
# Build fpx_detector.so (an NVBit tool) into build/fpx/detector, fetching the NVBit release
# into build/fpx if NVBIT_ROOT is not set. CUDA_HOME (default /usr/local/cuda; NVBit 1.8.2
# wants CUDA 12.3 or later), SM (default: the first GPU's compute capability, e.g. 120).
set -eu
here=$(cd "$(dirname "$0")" && pwd)
root=$(cd "$here/../../.." && pwd)
CUDA_HOME=${CUDA_HOME:-/usr/local/cuda}
SM=${SM:-$(nvidia-smi --query-gpu=compute_cap --format=csv,noheader | head -1 | tr -d .)}
NVBIT_VERSION=${NVBIT_VERSION:-1.8.2}
if [ -z "${NVBIT_ROOT:-}" ]; then
  NVBIT_ROOT=$root/build/fpx/nvbit_release_x86_64
  if [ ! -d "$NVBIT_ROOT" ]; then
    mkdir -p "$root/build/fpx"
    curl -fsSL -o "$root/build/fpx/nvbit.tar.bz2" \
      "https://github.com/NVlabs/NVBit/releases/download/v$NVBIT_VERSION/nvbit-Linux-x86_64-$NVBIT_VERSION.tar.bz2"
    tar -xjf "$root/build/fpx/nvbit.tar.bz2" -C "$root/build/fpx"
  fi
fi
export PATH=$CUDA_HOME/bin:$PATH
cmake -S "$here" -B "$root/build/fpx/detector" -DNVBIT_ROOT="$NVBIT_ROOT" \
  -DCMAKE_CUDA_COMPILER="$CUDA_HOME/bin/nvcc" -DCMAKE_CUDA_ARCHITECTURES="$SM" \
  -DNVBIT_TOOL_CUDA_ARCHITECTURES="$SM" >/dev/null
cmake --build "$root/build/fpx/detector" -j"$(nproc)"
echo "$root/build/fpx/detector/fpx_detector.so"
