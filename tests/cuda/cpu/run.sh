#!/usr/bin/env bash
# CUDA source on this processor (NFCXX_CUDA_TARGET=cpu, docs/notes/cuda-cpu.md): the programs of tests/cuda/vulkan, whose kernels
# pathb-c-emit turns into C. The runtime has the Vulkan one's interface, so the programs are the same. Skips (exit 0) without the
# Path B front end. Needs no GPU and no CUDA toolkit.
cd "$(dirname "$0")/../vulkan" || exit 2
root=$(cd ../../.. && pwd)
[ -x "$root/build/pathb/cmake/bin/cpfe" ] || { echo "SKIP: cuda cpu: needs scripts/setup-pathb.sh"; exit 0; }
out=$(mktemp -d); trap 'rm -rf "$out"' EXIT
export TMPDIR=$out NFCXX_CU_CACHE=$out/cache NFCXX_CUDA_TARGET=cpu
unset CUDA_HOME
"${CXX:-g++}" -std=c++17 -O2 -I"$root/lib/vulkan" -c host.cpp -o "$out/host.o" || { echo "FAIL host.cpp"; exit 1; }
rc=0
build() {   # NAME FLAGS...
  local n=$1; shift
  if ! env "$@" NFCXX_BACKEND=gcc "$root/nfcxx" -std=c++17 -I"$root/lib/vulkan" -I"$root/lib/cuda/host" "$n.cu" $([ "$n" = target ] && echo "$out/host.o") \
      -L"$root/build" -lnfcxx_cudart_cpu -Wl,-rpath,"$root/build" -o "$out/$n" > "$out/log" 2>&1; then
    echo "FAIL $n.cu does not build"; tail -n 20 "$out/log"; exit 1
  fi
  echo "ok   $n.cu builds"
}
build target & build fmad NFCXX_CUDA_FMAD=0 & wait
for t in target fmad; do
  [ -x "$out/$t" ] || { rc=1; continue; }
  for threads in 1 4; do
    NFCXX_CPU_THREADS=$threads timeout 120 "$out/$t" > "$out/run" 2>&1; s=$?
    [ $s = 0 ] && echo "ok   $t.cu runs on $threads threads" || { cat "$out/run"; echo "FAIL $t.cu on $threads threads: status $s"; rc=1; }
  done
done
exit $rc
