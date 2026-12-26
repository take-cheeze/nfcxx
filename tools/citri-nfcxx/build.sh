#!/usr/bin/env bash
# Builds build/libnfcllm.so: the kernels (src/engine.cu, by nfcxx, for Vulkan) and the loader (src/weights.cpp, by the host's compiler).
# Needs scripts/setup-edg.sh, scripts/setup-pathb.sh, ninja -C on tools/pathb-ptx-emit, tools/pathb-vulkan-emit and lib/vulkan, glslc and the Vulkan headers.
set -euo pipefail
cd "$(dirname "$0")"
root=$(cd ../.. && pwd)
mkdir -p build
ninja -C "$root/lib/vulkan" > /dev/null
"${CXX:-g++}" -std=c++17 -O3 -Wall -Wextra -fPIC -pthread -c src/weights.cpp -o build/weights.o
log=build/engine.log
if ! NFCXX_CUDA_TARGET=vulkan "$root/nfcxx" -std=c++17 -O2 -fPIC -I"$root/lib/vulkan" -I"$root/lib/cuda/host" \
    -c src/engine.cu -o build/engine.o > "$log" 2>&1; then
  grep -E 'error|nfcxx' -A3 "$log" >&2 || tail -n 20 "$log" >&2
  exit 1
fi
"${CXX:-g++}" -shared -pthread -o build/libnfcllm.so build/engine.o build/weights.o -L"$root/build" -lnfcxx_cudart_vk -Wl,-rpath,"$root/build" -Wl,--no-undefined
echo "built $PWD/build/libnfcllm.so"
