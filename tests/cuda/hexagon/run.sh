#!/usr/bin/env bash
# CUDA source on a Hexagon DSP (NFCXX_CUDA_TARGET=hexagon, docs/notes/cuda-cpu.md): the programs of tests/cuda/vulkan, their
# kernels built for the DSP and run there through the Hexagon worker of tools/onnx-remote-workers. Builds need HEXAGON_SDK_ROOT and
# HEXAGON_TOOLCHAIN; the runs need NFCXX_HEXAGON_WORKER=HOST:PORT. Skips (exit 0) what it has no means for.
cd "$(dirname "$0")/../vulkan" || exit 2
root=$(cd ../../.. && pwd)
[ -x "$root/build/pathb/cmake/bin/cpfe" ] || { echo "SKIP: cuda hexagon: needs scripts/setup-pathb.sh"; exit 0; }
[ -n "${HEXAGON_SDK_ROOT:-}" ] && [ -x "${HEXAGON_TOOLCHAIN:-}/bin/hexagon-clang" ] || { echo "SKIP: cuda hexagon: needs HEXAGON_SDK_ROOT and HEXAGON_TOOLCHAIN"; exit 0; }
"$root/scripts/setup-cuda-hexagon.sh" > /dev/null || { echo "FAIL scripts/setup-cuda-hexagon.sh"; exit 1; }
out=$(mktemp -d); trap 'rm -rf "$out"' EXIT
export TMPDIR=$out NFCXX_CU_CACHE=$out/cache NFCXX_CUDA_TARGET=hexagon
unset CUDA_HOME
"${CXX:-g++}" -std=c++17 -O2 -I"$root/lib/vulkan" -c host.cpp -o "$out/host.o" || { echo "FAIL host.cpp"; exit 1; }
build() {   # NAME FLAGS...
  local n=$1; shift
  if ! env "$@" NFCXX_BACKEND=gcc "$root/nfcxx" -std=c++17 -I"$root/lib/vulkan" -I"$root/lib/cuda/host" "$n.cu" $([ "$n" = target ] && echo "$out/host.o") \
      -L"$root/build" -lnfcxx_cudart_cpu -Wl,-rpath,"$root/build" -o "$out/$n" > "$out/log.$n" 2>&1; then
    echo "FAIL $n.cu does not build"; tail -n 20 "$out/log.$n"; return 1
  fi
  echo "ok   $n.cu builds"
}
build target & build fmad NFCXX_CUDA_FMAD=0 & wait
[ -x "$out/target" ] && [ -x "$out/fmad" ] || exit 1
[ -n "${NFCXX_HEXAGON_WORKER:-}" ] || { echo "SKIP: cuda hexagon: no NFCXX_HEXAGON_WORKER for the runs"; exit 0; }
rc=0
for t in target fmad; do
  timeout 120 "$out/$t" > "$out/run" 2>&1; s=$?
  [ $s = 0 ] && echo "ok   $t.cu runs on the DSP" || { cat "$out/run"; echo "FAIL $t.cu: status $s"; rc=1; }
done
exit $rc
