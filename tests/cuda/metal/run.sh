#!/usr/bin/env bash
# CUDA source on Metal (NFCXX_CUDA_TARGET=metal, docs/notes/cuda-metal.md): builds the programs of tests/cuda/vulkan, without
# their parts in double, and vec.cu, and runs them on the Mac's GPU. Skips (exit 0) off macOS or without the Path B front end. Needs no
# CUDA toolkit.
cd "$(dirname "$0")/../vulkan" || exit 2
root=$(cd ../../.. && pwd)
[ "$(uname -s)" = Darwin ] || { echo "SKIP: cuda metal: needs macOS"; exit 0; }
[ -x "$root/build/pathb/cmake/bin/cpfe" ] || { echo "SKIP: cuda metal: needs scripts/setup-pathb.sh"; exit 0; }
out=$(mktemp -d); trap 'rm -rf "$out"' EXIT
export TMPDIR=$out NFCXX_CU_CACHE=$out/cache NFCXX_CUDA_TARGET=metal
unset CUDA_HOME
flags=(-std=c++17 -DNFCXX_NO_DOUBLE -I"$root/lib/vulkan" -L"$root/build" -lnfcxx_cudart_mtl -Wl,-rpath,"$root/build")
"${CXX:-c++}" -std=c++17 -O2 -I"$root/lib/vulkan" -c host.cpp -o "$out/host.o" || { echo "FAIL host.cpp"; exit 1; }
if ! NFCXX_BACKEND=gcc "$root/nfcxx" "${flags[@]}" target.cu "$out/host.o" -o "$out/target" > "$out/log" 2>&1; then
  echo "FAIL target.cu does not build"; tail -n 30 "$out/log"; exit 1
fi
echo "ok   target.cu builds"
if ! NFCXX_CUDA_FMAD=0 NFCXX_BACKEND=gcc "$root/nfcxx" "${flags[@]}" -I"$root/lib/cuda/host" fmad.cu -o "$out/fmad" > "$out/log" 2>&1; then
  echo "FAIL fmad.cu does not build"; tail -n 30 "$out/log"; exit 1
fi
echo "ok   fmad.cu builds"
if ! NFCXX_BACKEND=gcc "$root/nfcxx" "${flags[@]}" -I"$root/lib/cuda/host" "$root/tests/cuda/metal/vec.cu" -o "$out/vec" > "$out/log" 2>&1; then
  echo "FAIL vec.cu does not build"; tail -n 30 "$out/log"; exit 1
fi
echo "ok   vec.cu builds"
for t in match warp order; do
  if ! NFCXX_BACKEND=gcc "$root/nfcxx" "${flags[@]}" -I"$root/lib/cuda/host" "$root/tests/cuda/metal/$t.cu" -o "$out/$t" > "$out/log" 2>&1; then
    echo "FAIL $t.cu does not build"; tail -n 30 "$out/log"; exit 1
  fi
  echo "ok   $t.cu builds"
done
# the host side of a .cu in a shared library: its function-local statics (a launch's kernel table is two of them)
guard=$root/tests/cuda/metal/guard
if ! NFCXX_BACKEND=gcc "$root/nfcxx" -std=c++17 -shared -fPIC "$guard.cpp" -o "$out/libguard.dylib" > "$out/log" 2>&1 ||
   ! "${CXX:-c++}" -std=c++17 "${guard}_main.cpp" "$out/libguard.dylib" -Wl,-rpath,"$out" -o "$out/guard" >> "$out/log" 2>&1; then
  echo "FAIL guard.cpp does not build"; tail -n 30 "$out/log"; exit 1
fi
"$out/guard" || exit 1
# an exception out of a shared library nfcxx builds, caught by the system compiler's handlers
thr=$root/tests/cuda/metal/throw
if ! NFCXX_BACKEND=gcc "$root/nfcxx" -std=c++17 -shared -fPIC "$thr.cpp" -o "$out/libthrow.dylib" > "$out/log" 2>&1 ||
   ! "${CXX:-c++}" -std=c++17 "${thr}_main.cpp" "$out/libthrow.dylib" -Wl,-rpath,"$out" -o "$out/throw" >> "$out/log" 2>&1; then
  echo "FAIL throw.cpp does not build"; tail -n 30 "$out/log"; exit 1
fi
"$out/throw" || exit 1
rc=0
for t in target fmad vec match warp order; do
  "$out/$t" > "$out/run" 2>&1; s=$?
  cat "$out/run"
  case $s in
    0) echo "ok   $t.cu runs";;
    77) echo "SKIP: cuda metal: no device for the run of $t.cu";;
    *) echo "FAIL $t.cu: status $s"; rc=1;;
  esac
done
exit $rc
