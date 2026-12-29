#!/usr/bin/env bash
# A kernel of the Metal target on PyTorch MPS tensors (docs/notes/cuda-metal.md). PYTHON is a Python that has torch (default
# python3); skips without it, off macOS, or without the Path B front end.
cd "$(dirname "$0")" || exit 2
root=$(cd ../../../.. && pwd)
py=${PYTHON:-python3}
[ "$(uname -s)" = Darwin ] || { echo "SKIP: cuda metal: needs macOS"; exit 0; }
[ -x "$root/build/pathb/cmake/bin/cpfe" ] || { echo "SKIP: cuda metal: needs scripts/setup-pathb.sh"; exit 0; }
"$py" -c 'import torch, sys; sys.exit(not torch.backends.mps.is_available())' 2> /dev/null ||
  { echo "SKIP: cuda metal: $py has no torch with MPS (set PYTHON)"; exit 0; }
out=$(mktemp -d); trap 'rm -rf "$out"' EXIT
export NFCXX_CU_CACHE=$out/cache NFCXX_CUDA_TARGET=metal NFCXX_BACKEND=gcc
unset CUDA_HOME
"$root/nfcxx" -std=c++17 -I"$root/lib/vulkan" -I"$root/lib/metal" -shared -fPIC mps.cu -L"$root/build" -lnfcxx_cudart_mtl \
  -Wl,-rpath,"$root/build" -o "$out/mps.dylib" > "$out/log" 2>&1 || { echo "FAIL mps.cu does not build"; tail -n 20 "$out/log"; exit 1; }
"$py" mps.py "$out/mps.dylib"
