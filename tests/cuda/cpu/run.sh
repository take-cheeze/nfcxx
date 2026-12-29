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
# Kernels written by hand in place of compiled ones (tests/cuda/native): native.cu's kernel with kernels.c, and the vector
# operations of lib/cuda/cpu/native/lanes.h (lanes.cu, lanes_kernel.c) against the host's (lanes_expect.c).
nat=$root/tests/cuda/native
build_native() {   # NAME OBJECTS...
  local n=$1; shift
  if ! NFCXX_BACKEND=gcc "$root/nfcxx" -std=c++17 -I"$root/lib/vulkan" -I"$root/lib/cuda/host" "$nat/$n.cu" "$@" \
      -L"$root/build" -lnfcxx_cudart_cpu -Wl,-rpath,"$root/build" -lm -o "$out/$n" > "$out/log.$n" 2>&1; then
    echo "FAIL $n.cu does not build"; tail -n 20 "$out/log.$n"; return 1
  fi
  echo "ok   $n.cu builds"
}
"${CC:-cc}" -O2 -fno-math-errno -I"$root/lib/cuda/cpu" -c "$nat/lanes_expect.c" -o "$out/lanes_expect.o" || { echo "FAIL lanes_expect.c"; exit 1; }
"$root/scripts/nfcxx-cuda-native.sh" cpu "$out/kernels.so" "$nat/kernels.c" && "$root/scripts/nfcxx-cuda-native.sh" cpu "$out/lanes.so" "$nat/lanes_kernel.c" ||
  { echo "FAIL scripts/nfcxx-cuda-native.sh cpu"; exit 1; }
build target & build fmad NFCXX_CUDA_FMAD=0 & build_native native & build_native lanes "$out/lanes_expect.o" & wait
for t in target fmad; do
  [ -x "$out/$t" ] || { rc=1; continue; }
  for threads in 1 4; do
    NFCXX_CPU_THREADS=$threads timeout 120 "$out/$t" > "$out/run" 2>&1; s=$?
    [ $s = 0 ] && echo "ok   $t.cu runs on $threads threads" || { cat "$out/run"; echo "FAIL $t.cu on $threads threads: status $s"; rc=1; }
  done
done
run() {   # WHAT COMMAND...
  local what=$1; shift
  timeout 120 "$@" > "$out/run" 2>&1; local s=$?
  [ $s = 0 ] && echo "ok   $what" || { cat "$out/run"; echo "FAIL $what: status $s"; rc=1; }
}
if [ -x "$out/native" ] && [ -x "$out/lanes" ]; then
  run "native.cu runs as compiled" "$out/native"
  for threads in 1 4; do
    run "native.cu runs with its kernel written by hand on $threads threads" env NFCXX_CPU_THREADS=$threads NFCXX_CUDA_NATIVE="$out/kernels.so" "$out/native" native
  done
  run "lanes.cu: the vector operations are the host's" env NFCXX_CUDA_NATIVE="$out/lanes.so" "$out/lanes"
else
  rc=1
fi
# Kernels with default arguments, launched with some of them left out.
if NFCXX_BACKEND=gcc "$root/nfcxx" -std=c++17 -I"$root/lib/vulkan" -I"$root/lib/cuda/host" "$root/tests/cuda/launch/default_args.cu" \
    -L"$root/build" -lnfcxx_cudart_cpu -Wl,-rpath,"$root/build" -o "$out/default_args" > "$out/log" 2>&1; then
  run "default_args.cu: left-out launch arguments take the kernel's defaults" "$out/default_args"
else
  tail -n 20 "$out/log"; echo "FAIL default_args.cu does not build"; rc=1
fi
# The integer device-wide CUB algorithms (lib/cuda/cub/device.cu), their kernels run on this processor.
if NFCXX_BACKEND=gcc "$root/nfcxx" -std=c++17 -I"$root/lib/vulkan" -I"$root/lib/cuda/host" -c "$root/lib/cuda/cub/device.cu" \
     -o "$out/cub_device.o" > "$out/log" 2>&1 &&
   NFCXX_BACKEND=gcc "$root/nfcxx" -std=c++17 -I"$root/lib/vulkan" -I"$root/lib/cuda/host" "$root/tests/cuda/intrinsics/cub_device_int.cu" \
     "$out/cub_device.o" -L"$root/build" -lnfcxx_cudart_cpu -Wl,-rpath,"$root/build" -o "$out/cub_int" >> "$out/log" 2>&1; then
  run "cub_device_int.cu: the integer device-wide CUB algorithms" "$out/cub_int"
else
  tail -n 20 "$out/log"; echo "FAIL cub_device_int.cu does not build"; rc=1
fi
exit $rc
