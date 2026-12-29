#!/usr/bin/env bash
# What of InstantGS's kernels builds for Metal (docs/notes/cuda-metal.md, "InstantGS"). Each device file is built and each of
# its kernels' shaders compiled; nothing of InstantGS is run. Fails when a file listed in `builds` no longer does. INSTANTGS_DIR is a
# checkout of github.com/jonggul2/InstantGS at e2a14b9; without it, or off macOS, or without the Path B front end: skip.
root=$(cd "$(dirname "$0")/../../.." && pwd)
[ "$(uname -s)" = Darwin ] || { echo "SKIP: cuda metal: needs macOS"; exit 0; }
[ -x "$root/build/pathb/cmake/bin/cpfe" ] || { echo "SKIP: cuda metal: needs scripts/setup-pathb.sh"; exit 0; }
[ -d "${INSTANTGS_DIR:-}/instantgs" ] || { echo "SKIP: cuda metal: set INSTANTGS_DIR to a checkout of InstantGS"; exit 0; }
src=$(cd "$INSTANTGS_DIR/instantgs" && pwd)
out=$(mktemp -d); trap 'rm -rf "$out"' EXIT
export TMPDIR=$out NFCXX_CU_CACHE=$out/cache NFCXX_CUDA_TARGET=metal NFCXX_BACKEND=gcc
unset CUDA_HOME
"${CXX:-c++}" -std=c++17 -fobjc-arc -framework Metal -framework Foundation "$root/tests/cuda/metal/compile_shaders.mm" -o "$out/compile" ||
  { echo "FAIL compile_shaders.mm"; exit 1; }
builds="rasterizer/backward rasterizer/backward_step rasterizer/forward training/knn training/loss training/optimizer_kernels
  training/densification/densification_kernels training/densification/densification_select
  training/densification/statistics_kernels training/densification/structure_tensor_kernels training/storage/storage_kernels"
rc=0
for f in $builds; do
  o=$out/${f##*/}.o
  if ! "$root/nfcxx" -std=c++17 -I"$root/lib/vulkan" -I"$root/lib/cuda/host" -I"$src" -c "$src/$f.cu" -o "$o" > "$out/log" 2>&1; then
    echo "FAIL $f.cu does not build"; tail -n 20 "$out/log"; rc=1; continue
  fi
  "$out/compile" "$o"; s=$?
  case $s in
    0) echo "ok   $f.cu";;
    77) exit 0;;
    *) echo "FAIL $f.cu: a shader does not compile"; rc=1;;
  esac
done
# common/radix_sort.cu uses CUB's onesweep agents: instantgs/radix_sort.cu is its replacement, and this one runs
port=$root/tests/cuda/metal/instantgs
flags=(-std=c++17 -I"$root/lib/vulkan" -I"$root/lib/cuda/host" -I"$src")
if "$root/nfcxx" "${flags[@]}" -c "$port/radix_sort.cu" -o "$out/radix_sort.o" > "$out/log" 2>&1 &&
   "$root/nfcxx" "${flags[@]}" "$port/radix_sort_test.cu" "$out/radix_sort.o" -L"$root/build" -lnfcxx_cudart_mtl \
     -Wl,-rpath,"$root/build" -o "$out/radix_sort_test" > "$out/log" 2>&1; then
  "$out/radix_sort_test" || rc=1
else
  echo "FAIL the radix sort does not build"; tail -n 20 "$out/log"; rc=1
fi
exit $rc
