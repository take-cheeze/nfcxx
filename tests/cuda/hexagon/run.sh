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
# Kernels written by hand in place of compiled ones (tests/cuda/native), here with the DSP's vector unit: native.cu's kernel with
# kernels.c, and the vector operations of lib/cuda/cpu/native/lanes.h (lanes.cu, lanes_kernel.c) against the host's (lanes_expect.c).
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
"$root/scripts/nfcxx-cuda-native.sh" hexagon "$out/kernels.o" "$nat/kernels.c" && "$root/scripts/nfcxx-cuda-native.sh" hexagon "$out/lanes.o" "$nat/lanes_kernel.c" &&
  "$root/scripts/nfcxx-cuda-native.sh" hexagon "$out/cub.o" "$root/lib/cuda/cpu/native/cub.c" ||
  { echo "FAIL scripts/nfcxx-cuda-native.sh hexagon"; exit 1; }
# Halves (tests/cuda/cpu/halves.cu): with their floats kept beside their bits, the default, and with bits only.
build_halves() {   # TAG FLAGS...
  local n=$1; shift
  if ! env "$@" NFCXX_BACKEND=gcc "$root/nfcxx" -std=c++17 -I"$root/lib/vulkan" -I"$root/lib/cuda/host" "$root/tests/cuda/cpu/halves.cu" \
      -L"$root/build" -lnfcxx_cudart_cpu -Wl,-rpath,"$root/build" -o "$out/halves-$n" > "$out/log.halves-$n" 2>&1; then
    echo "FAIL halves.cu ($n) does not build"; tail -n 20 "$out/log.halves-$n"; return 1
  fi
}
# Operations of a warp (tests/cuda/cpu/warp.cu): reductions, votes, groups of lanes, lanes that leave. Rounding (rounding.cu):
# floorf and its kin, a fused product and sum rounded down (the DSP's own rounding mode), e4m3 pairs as halves.
build_own() {   # NAME
  if ! NFCXX_BACKEND=gcc "$root/nfcxx" -std=c++17 -I"$root/lib/vulkan" -I"$root/lib/cuda/host" "$root/tests/cuda/cpu/$1.cu" \
      -L"$root/build" -lnfcxx_cudart_cpu -Wl,-rpath,"$root/build" -o "$out/$1" > "$out/log.$1" 2>&1; then
    echo "FAIL $1.cu does not build"; tail -n 20 "$out/log.$1"; return 1
  fi
  echo "ok   $1.cu builds"
}
build target & build_own warp & build_own rounding & build_own language & build_own library & build_own stdlib & build_own wide & build_native cub "$root/lib/cuda/cub/device.cu" & build fmad NFCXX_CUDA_FMAD=0 & build_native native & build_native lanes "$out/lanes_expect.o" &
build_halves floats NFCXX_UNUSED=1 & build_halves bits NFCXX_CPU_HALF_FLOATS=0 & wait
[ -x "$out/target" ] && [ -x "$out/fmad" ] && [ -x "$out/native" ] && [ -x "$out/lanes" ] && [ -x "$out/halves-floats" ] && [ -x "$out/halves-bits" ] && [ -x "$out/warp" ] && [ -x "$out/rounding" ] && [ -x "$out/cub" ] || exit 1
[ -n "${NFCXX_HEXAGON_WORKER:-}" ] || { echo "SKIP: cuda hexagon: no NFCXX_HEXAGON_WORKER for the runs"; exit 0; }
rc=0
for t in target fmad; do
  timeout 120 "$out/$t" > "$out/run" 2>&1; s=$?
  [ $s = 0 ] && echo "ok   $t.cu runs on the DSP" || { cat "$out/run"; echo "FAIL $t.cu: status $s"; rc=1; }
done
run() {   # WHAT COMMAND...
  local what=$1; shift
  timeout 120 "$@" > "$out/run" 2>&1; local s=$?
  [ $s = 0 ] && echo "ok   $what" || { cat "$out/run"; echo "FAIL $what: status $s"; rc=1; }
}
want=$(timeout 120 "$out/halves-bits" 2>&1)
case $want in "halves "*) ;; *) echo "FAIL halves.cu with bits only: $want"; rc=1 ;; esac
for threads in 1 4; do
  got=$(NFCXX_HEXAGON_THREADS=$threads timeout 120 "$out/halves-floats" 2>&1)
  [ "$got" = "$want" ] && echo "ok   halves.cu on $threads threads of the DSP gives what the bits alone give" || { echo "FAIL halves.cu on $threads threads of the DSP: $got, not $want"; rc=1; }
done
for threads in 1 4; do run "warp.cu: every thread's values are the host's on $threads threads of the DSP" env NFCXX_HEXAGON_THREADS=$threads "$out/warp"; done
for threads in 1 4; do run "rounding.cu: floors, a sum rounded down and e4m3 are the host's on $threads threads of the DSP" env NFCXX_HEXAGON_THREADS=$threads "$out/rounding"; done
# What a processor's kernels may use beyond a GPU's (tests/cuda/cpu/language.cu): printf (the DSP's text comes back with the
# launch's answer), calls through pointers, variable-length arrays, bit-fields.
want_language=$'thread 0 value 1.50 big 5000000000   str|7   |x 100%\nthread 1 value 1.50 big 5000000001   str|7   |x 100%\nthread 2 value 1.50 big 5000000002   str|7   |x 100%\nlanguage: 0 wrong'
if [ -x "$out/language" ]; then
  for threads in 1 4; do
    got=$(NFCXX_HEXAGON_THREADS=$threads timeout 120 "$out/language" 2>&1)
    [ "$got" = "$want_language" ] && echo "ok   language.cu: printf, function pointers and tables of them, virtual calls, variable-length arrays, alloca, structs through function pointers and bit-fields on $threads threads of the DSP" ||
      { echo "$got" | tail -n 5; echo "FAIL language.cu on $threads threads of the DSP"; rc=1; }
  done
else
  echo "FAIL language.cu does not build for hexagon"; rc=1
fi
# The C library in kernels (tests/cuda/cpu/library.cu): math in both precisions, strings and memory, the heap, more atomics.
if [ -x "$out/library" ]; then
  for threads in 1 4; do
    got=$(NFCXX_HEXAGON_THREADS=$threads timeout 120 "$out/library" 2>&1)
    [ "$got" = "library: 0 wrong" ] && echo "ok   library.cu: the C library's math, strings and heap, CUDA's integer and atomic functions on $threads threads of the DSP" ||
      { echo "$got" | tail -n 5; echo "FAIL library.cu on $threads threads of the DSP"; rc=1; }
  done
else
  echo "FAIL library.cu does not build"; rc=1
fi
# The standard library's names in kernels (tests/cuda/cpu/stdlib.cu): min, max, swap, abs, the math's overloads, limits, pair, array, traits.
if [ -x "$out/stdlib" ]; then
  got=$(NFCXX_HEXAGON_THREADS=4 timeout 120 "$out/stdlib" cpu 2>&1)
  [ "$got" = "stdlib: 0 wrong" ] && echo "ok   stdlib.cu: the standard library's functions, algorithms, tuple, complex, optional, limits and traits in a kernel of the DSP" ||
    { echo "$got" | tail -n 5; echo "FAIL stdlib.cu of the DSP"; rc=1; }
else
  echo "FAIL stdlib.cu does not build"; rc=1
fi
# __int128, long double and the containers on the heap in a kernel (tests/cuda/cpu/wide.cu).
if [ -x "$out/wide" ]; then
  for threads in 1 4; do
    got=$(NFCXX_HEXAGON_THREADS=$threads timeout 200 "$out/wide" 2>&1)
    [ "$got" = "wide: 0 wrong" ] && echo "ok   wide.cu: __int128, long double, std::vector, std::string and std::unique_ptr in a kernel on $threads threads of the DSP" ||
      { echo "$got" | tail -n 5; echo "FAIL wide.cu on $threads threads of the DSP"; rc=1; }
  done
else
  echo "FAIL wide.cu does not build"; rc=1
fi
run "cub.cu: sort, sums and selection are the host's, compiled, on the DSP" "$out/cub"
for threads in 1 4; do   # written by hand (lib/cuda/cpu/native/cub.c): the report has to name all eight kernels
  got=$(NFCXX_HEXAGON_THREADS=$threads NFCXX_CPU_TRACE=1 NFCXX_CUDA_NATIVE="$out/cub.o" timeout 120 "$out/cub" 2>&1); s=$?
  [ $s = 0 ] && [ "$(grep -c 'by hand' <<< "$got")" = 8 ] && echo "ok   cub.cu: the same with its eight kernels written by hand on $threads threads of the DSP" ||
    { echo "$got"; echo "FAIL cub.cu with kernels written by hand on $threads threads of the DSP: status $s"; rc=1; }
done
run "native.cu runs as compiled on the DSP" "$out/native"
for threads in 1 4; do
  run "native.cu runs with its kernel written by hand on $threads threads of the DSP" env NFCXX_HEXAGON_THREADS=$threads NFCXX_CUDA_NATIVE="$out/kernels.o" "$out/native" native
done
run "lanes.cu: the DSP's vector operations are the host's" env NFCXX_CUDA_NATIVE="$out/lanes.o" "$out/lanes"
# std::execution::par_unseq (scripts/stdpar-build.rb --target=hexagon, docs/notes/stdpar.md): the algorithms' results, and what
# the host and the device see of each other's writes. Loops must have run on the DSP, and with NFCXX_STDPAR=0 all on the host.
sp=$root/tests/cuda/stdpar
# (exec.cpp: the same through stdexec's bulk on nfcxx_stdexec::device_scheduler, with NFCXX_STDEXEC_INCLUDE=stdexec's include directory)
tests="algo mirror math"
[ -n "${NFCXX_STDEXEC_INCLUDE:-}" ] && tests="$tests exec" || echo "SKIP: stdpar exec.cpp: needs NFCXX_STDEXEC_INCLUDE"
for t in $tests; do
  "$root/scripts/stdpar-build.rb" --target=hexagon $([ $t = exec ] && echo "-std=c++20 -I$NFCXX_STDEXEC_INCLUDE") "$sp/$t.cpp" -o "$out/stdpar_$t" > "$out/log.stdpar_$t" 2>&1 &
done
wait
for t in $tests; do
  if [ -x "$out/stdpar_$t" ]; then
    got=$(NFCXX_STDPAR_TRACE=1 timeout 120 "$out/stdpar_$t" 2> "$out/trace"); s=$?
    [ $s = 0 ] && [ "$got" = "stdpar $t: 0 wrong" ] && grep -q "stdpar: device" "$out/trace" && echo "ok   stdpar $t.cpp on the DSP ($(grep -c 'stdpar: device' "$out/trace") loops, $(grep -c 'stdpar: host' "$out/trace") on the host)" ||
      { tail -n 5 "$out/trace"; echo "FAIL stdpar $t.cpp on the DSP: status $s, $got"; rc=1; }
    got=$(NFCXX_STDPAR=0 NFCXX_STDPAR_TRACE=1 timeout 120 "$out/stdpar_$t" 2> "$out/trace"); s=$?
    [ $s = 0 ] && [ "$got" = "stdpar $t: 0 wrong" ] && ! grep -q "stdpar: device" "$out/trace" && echo "ok   stdpar $t.cpp with NFCXX_STDPAR=0" ||
      { tail -n 5 "$out/trace"; echo "FAIL stdpar $t.cpp with NFCXX_STDPAR=0: status $s, $got"; rc=1; }
  else
    grep -v '^ *$' "$out/log.stdpar_$t" | tail -n 20; echo "FAIL stdpar $t.cpp does not build for hexagon"; rc=1
  fi
done
exit $rc
