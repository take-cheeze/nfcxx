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
"$root/scripts/nfcxx-cuda-native.sh" cpu "$out/kernels.so" "$nat/kernels.c" && "$root/scripts/nfcxx-cuda-native.sh" cpu "$out/lanes.so" "$nat/lanes_kernel.c" &&
  "$root/scripts/nfcxx-cuda-native.sh" cpu "$out/cub.so" "$root/lib/cuda/cpu/native/cub.c" ||
  { echo "FAIL scripts/nfcxx-cuda-native.sh cpu"; exit 1; }
# Halves (halves.cu): with their floats kept beside their bits, the default; that with the conversion in software; bits only.
build_halves() {   # TAG FLAGS...
  local n=$1; shift
  if ! env "$@" NFCXX_BACKEND=gcc "$root/nfcxx" -std=c++17 -I"$root/lib/vulkan" -I"$root/lib/cuda/host" "$root/tests/cuda/cpu/halves.cu" \
      -L"$root/build" -lnfcxx_cudart_cpu -Wl,-rpath,"$root/build" -o "$out/halves-$n" > "$out/log.halves-$n" 2>&1; then
    echo "FAIL halves.cu ($n) does not build"; tail -n 20 "$out/log.halves-$n"; return 1
  fi
}
flags=(-O2 -fno-strict-aliasing -I"$root/lib/cuda/cpu")
grep -qE '^flags\s*:.*\bf16c\b' /proc/cpuinfo 2>/dev/null && flags+=(-mf16c)
"${CC:-cc}" "${flags[@]}" "$root/tests/cuda/cpu/half_round.c" -o "$out/half_round" -lpthread -lm || { echo "FAIL half_round.c"; exit 1; }
# Operations of a warp (tests/cuda/cpu/warp.cu): reductions, votes, groups of lanes, lanes that leave. Rounding (rounding.cu):
# floorf and its kin, a fused product and sum rounded down, e4m3 pairs as halves; rounding.c has the first for a sample of floats.
build_own() {   # NAME
  if ! NFCXX_BACKEND=gcc "$root/nfcxx" -std=c++17 -I"$root/lib/vulkan" -I"$root/lib/cuda/host" "$root/tests/cuda/cpu/$1.cu" \
      -L"$root/build" -lnfcxx_cudart_cpu -Wl,-rpath,"$root/build" -o "$out/$1" > "$out/log.$1" 2>&1; then
    echo "FAIL $1.cu does not build"; tail -n 20 "$out/log.$1"; return 1
  fi
  echo "ok   $1.cu builds"
}
"${CC:-cc}" -O2 -fno-math-errno -I"$root/lib/cuda/cpu" "$root/tests/cuda/cpu/rounding.c" -o "$out/rounding_c" -lm || { echo "FAIL rounding.c"; exit 1; }
build target & build_own warp & build_own rounding & build_own language & build_own library & build_own stdlib & build_own wide & build_native cub "$root/lib/cuda/cub/device.cu" & build fmad NFCXX_CUDA_FMAD=0 & build_native native & build_native lanes "$out/lanes_expect.o" &
build_halves floats NFCXX_UNUSED=1 & build_halves soft NFCXX_CPU_NATIVE_HALF=0 & build_halves bits NFCXX_CPU_HALF_FLOATS=0 NFCXX_CPU_NATIVE_HALF=0 & wait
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
run "half_round.c: the halves that keep their floats round as the conversions do" "$out/half_round" 251
if [ -x "$out/halves-floats" ] && [ -x "$out/halves-soft" ] && [ -x "$out/halves-bits" ]; then
  want=$(NFCXX_CPU_THREADS=1 timeout 120 "$out/halves-bits" 2>&1)
  case $want in "halves "*) ;; *) echo "FAIL halves.cu with bits only: $want"; rc=1 ;; esac
  for t in "floats 1" "floats 4" "soft 1" "bits 4"; do
    set -- $t
    got=$(NFCXX_CPU_THREADS=$2 timeout 120 "$out/halves-$1" 2>&1)
    [ "$got" = "$want" ] && echo "ok   halves.cu ($1, $2 threads) gives what the bits alone give" || { echo "FAIL halves.cu ($1, $2 threads): $got, not $want"; rc=1; }
  done
else
  rc=1
fi
if [ -x "$out/warp" ]; then
  for threads in 1 4; do run "warp.cu: every thread's values are the host's on $threads threads" env NFCXX_CPU_THREADS=$threads "$out/warp"; done
else
  rc=1
fi
run "rounding.c: floor, ceil, trunc and rint without the library are the library's" "$out/rounding_c"
# What a processor's kernels may use beyond a GPU's (language.cu): printf, calls through pointers, variable-length arrays, bit-fields.
want_language=$'thread 0 value 1.50 big 5000000000   str|7   |x 100%\nthread 1 value 1.50 big 5000000001   str|7   |x 100%\nthread 2 value 1.50 big 5000000002   str|7   |x 100%\nlanguage: 0 wrong'
if [ -x "$out/language" ]; then
  for threads in 1 4; do
    got=$(NFCXX_CPU_THREADS=$threads timeout 120 "$out/language" 2>&1)
    [ "$got" = "$want_language" ] && echo "ok   language.cu: printf, function pointers and tables of them, virtual calls, variable-length arrays, alloca, structs through function pointers and bit-fields on $threads threads" ||
      { echo "$got" | tail -n 5; echo "FAIL language.cu on $threads threads"; rc=1; }
  done
else
  rc=1
fi
# The C library in kernels (tests/cuda/cpu/library.cu): math in both precisions, strings and memory, the heap, more atomics.
if [ -x "$out/library" ]; then
  for threads in 1 4; do
    got=$(NFCXX_CPU_THREADS=$threads timeout 120 "$out/library" 2>&1)
    [ "$got" = "library: 0 wrong" ] && echo "ok   library.cu: the C library's math, strings and heap, CUDA's integer and atomic functions on $threads threads" ||
      { echo "$got" | tail -n 5; echo "FAIL library.cu on $threads threads"; rc=1; }
  done
else
  echo "FAIL library.cu does not build"; rc=1
fi
# The standard library's names in kernels (tests/cuda/cpu/stdlib.cu): min, max, swap, abs, the math's overloads, limits, pair, array, traits.
if [ -x "$out/stdlib" ]; then
  got=$(NFCXX_CPU_THREADS=4 timeout 120 "$out/stdlib" cpu 2>&1)
  [ "$got" = "stdlib: 0 wrong" ] && echo "ok   stdlib.cu: the standard library's functions, algorithms, tuple, complex, optional, limits and traits in a kernel" ||
    { echo "$got" | tail -n 5; echo "FAIL stdlib.cu"; rc=1; }
else
  echo "FAIL stdlib.cu does not build"; rc=1
fi
# __int128, long double and the containers on the heap in a kernel (tests/cuda/cpu/wide.cu).
if [ -x "$out/wide" ]; then
  for threads in 1 4; do
    got=$(NFCXX_CPU_THREADS=$threads timeout 200 "$out/wide" 2>&1)
    [ "$got" = "wide: 0 wrong" ] && echo "ok   wide.cu: __int128, long double, std::vector, std::string and std::unique_ptr in a kernel on $threads threads" ||
      { echo "$got" | tail -n 5; echo "FAIL wide.cu on $threads threads"; rc=1; }
  done
else
  echo "FAIL wide.cu does not build"; rc=1
fi
if [ -x "$out/rounding" ]; then
  run "rounding.cu: floors, a sum rounded down and e4m3 are the host's" "$out/rounding"
else
  rc=1
fi
# The integer kernels of device-wide CUB (tests/cuda/native/cub.cu): compiled, and written by hand (lib/cuda/cpu/native/cub.c),
# where the report of NFCXX_CPU_TRACE=1 has to name all eight of them.
if [ -x "$out/cub" ]; then
  run "cub.cu: sort, sums and selection are the host's, compiled" "$out/cub"
  for threads in 1 4; do
    got=$(NFCXX_CPU_THREADS=$threads NFCXX_CPU_TRACE=1 NFCXX_CUDA_NATIVE="$out/cub.so" timeout 120 "$out/cub" 2>&1); s=$?
    [ $s = 0 ] && [ "$(grep -c 'by hand' <<< "$got")" = 8 ] && echo "ok   cub.cu: the same with its eight kernels written by hand on $threads threads" ||
      { echo "$got"; echo "FAIL cub.cu with kernels written by hand on $threads threads: status $s"; rc=1; }
  done
else
  rc=1
fi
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
# std::execution::par_unseq (scripts/stdpar-build.rb --target=cpu, docs/notes/stdpar.md): the algorithms' results, and what
# the host and the device see of each other's writes. Loops must have run on this processor, and with NFCXX_STDPAR=0 all on the host.
sp=$root/tests/cuda/stdpar
# (exec.cpp: the same through stdexec's bulk on nfcxx_stdexec::device_scheduler, with NFCXX_STDEXEC_INCLUDE=stdexec's include directory)
tests="algo mirror math"
[ -n "${NFCXX_STDEXEC_INCLUDE:-}" ] && tests="$tests exec" || echo "SKIP: stdpar exec.cpp: needs NFCXX_STDEXEC_INCLUDE"
for t in $tests; do
  "$root/scripts/stdpar-build.rb" --target=cpu $([ $t = exec ] && echo "-std=c++20 -I$NFCXX_STDEXEC_INCLUDE") "$sp/$t.cpp" -o "$out/stdpar_$t" > "$out/log.stdpar_$t" 2>&1 &
done
wait
for t in $tests; do
  if [ -x "$out/stdpar_$t" ]; then
    got=$(NFCXX_STDPAR_TRACE=1 timeout 120 "$out/stdpar_$t" 2> "$out/trace"); s=$?
    [ $s = 0 ] && [ "$got" = "stdpar $t: 0 wrong" ] && grep -q "stdpar: device" "$out/trace" && echo "ok   stdpar $t.cpp on this processor ($(grep -c 'stdpar: device' "$out/trace") loops, $(grep -c 'stdpar: host' "$out/trace") on the host)" ||
      { tail -n 5 "$out/trace"; echo "FAIL stdpar $t.cpp on this processor: status $s, $got"; rc=1; }
    got=$(NFCXX_STDPAR=0 NFCXX_STDPAR_TRACE=1 timeout 120 "$out/stdpar_$t" 2> "$out/trace"); s=$?
    [ $s = 0 ] && [ "$got" = "stdpar $t: 0 wrong" ] && ! grep -q "stdpar: device" "$out/trace" && echo "ok   stdpar $t.cpp with NFCXX_STDPAR=0" ||
      { tail -n 5 "$out/trace"; echo "FAIL stdpar $t.cpp with NFCXX_STDPAR=0: status $s, $got"; rc=1; }
  else
    grep -v '^ *$' "$out/log.stdpar_$t" | tail -n 20; echo "FAIL stdpar $t.cpp does not build for cpu"; rc=1
  fi
done
exit $rc
