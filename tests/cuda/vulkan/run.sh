#!/usr/bin/env bash
# CUDA source on Vulkan (NFCXX_CUDA_TARGET=vulkan, docs/notes/cuda-vulkan.md): builds target.cu and runs it on the device that
# the runtime takes first (NFCXX_VK_DEVICE chooses). Skips (exit 0) without glslc, the Vulkan headers or the Path B front end, and
# the run alone without a device that has what the kernels need. Needs no CUDA toolkit.
cd "$(dirname "$0")" || exit 2
root=$(cd ../../.. && pwd)
command -v "${NFCXX_GLSLC:-glslc}" > /dev/null || { echo "SKIP: cuda vulkan: needs glslc (shaderc)"; exit 0; }
echo '#include <vulkan/vulkan.h>' | "${CXX:-g++}" -E -x c++ - > /dev/null 2>&1 || { echo "SKIP: cuda vulkan: needs the Vulkan headers"; exit 0; }
[ -x "$root/build/pathb/cmake/bin/cpfe" ] || { echo "SKIP: cuda vulkan: needs scripts/setup-pathb.sh"; exit 0; }
out=$(mktemp -d); trap 'rm -rf "$out"' EXIT
export TMPDIR=$out NFCXX_CU_CACHE=$out/cache NFCXX_CUDA_TARGET=vulkan
unset CUDA_HOME
"${CXX:-g++}" -std=c++17 -O2 -I"$root/lib/vulkan" -c host.cpp -o "$out/host.o" || { echo "FAIL host.cpp"; exit 1; }
if ! NFCXX_BACKEND=gcc "$root/nfcxx" -std=c++17 -I"$root/lib/vulkan" target.cu "$out/host.o" -L"$root/build" -lnfcxx_cudart_vk \
    -Wl,-rpath,"$root/build" -o "$out/target" > "$out/log" 2>&1; then
  echo "FAIL target.cu does not build"; tail -n 20 "$out/log"; exit 1
fi
echo "ok   target.cu builds"
timeout 60 "$out/target" > "$out/run" 2>&1; s=$?
cat "$out/run"
case $s in
  0) echo "ok   target.cu runs";;
  77) echo "SKIP: cuda vulkan: no device for the run";;
  *) echo "FAIL target.cu: status $s"; exit 1;;
esac
