#!/usr/bin/env bash
# Build the paper's 19 benchmark programs (Table III) for this GPU: native SASS only
# (-arch=sm_XX, no PTX to JIT, so the SASS the analysis reads is the SASS NVBit sees),
# with -lineinfo for the detector's source locations.
#   tools/fpx-static/bench/fetch.sh && tools/fpx-static/bench/build.sh [OUT]
# CUDA_HOME (default /usr/local/cuda), SM (default: the first GPU's, e.g. 120).
set -u
here=$(cd "$(dirname "$0")" && pwd)
root=$(cd "$here/../../.." && pwd)
src=${FPX_BENCH_SRC:-$root/build/fpx/bench}
out=${1:-$root/build/fpx/out}
CUDA_HOME=${CUDA_HOME:-/usr/local/cuda}
SM=${SM:-$(nvidia-smi --query-gpu=compute_cap --format=csv,noheader 2>/dev/null | head -1 | tr -d .)}
# cudaThreadSynchronize was removed in CUDA 12; these 2009-2015 programs still call it.
NVCC="$CUDA_HOME/bin/nvcc -arch=sm_$SM -lineinfo -O3 -w -DcudaThreadSynchronize=cudaDeviceSynchronize"
mkdir -p "$out"
fail=0
build() { # name, dir, nvcc args...
  local name=$1 dir=$2; shift 2
  if (cd "$dir" && $NVCC "$@" -o "$out/$name" >"$out/$name.log" 2>&1); then
    echo "built $name"
  else
    echo "FAILED $name (see $out/$name.log)"; fail=1
  fi
}
pb=$src/PolyBench-ACC/CUDA
pbflags="-I$pb/utilities"
build LU        $pb/linear-algebra/solvers/lu           $pbflags lu.cu
build 2DConv    $pb/stencils/convolution-2d             $pbflags 2DConvolution.cu
build 3DConv    $pb/stencils/convolution-3d             $pbflags 3DConvolution.cu
build ATAX      $pb/linear-algebra/kernels/atax         $pbflags atax.cu
build BICG      $pb/linear-algebra/kernels/bicg         $pbflags bicg.cu
build FDTD-2D   $pb/stencils/fdtd-2d                    $pbflags fdtd2d.cu
build GEMVER    $pb/linear-algebra/kernels/gemver       $pbflags gemver.cu
build GRAMSCHM  $pb/linear-algebra/solvers/gramschmidt  $pbflags gramschmidt.cu
build mvt       $pb/linear-algebra/kernels/mvt          $pbflags mvt.cu
build SYR2K     $pb/linear-algebra/kernels/syr2k        $pbflags syr2k.cu

ro=$src/gpu-rodinia/cuda
build hotspot3D $ro/hotspot3D 3D.cu
# backprop's .c files are K&R C, which nvcc would compile as C++: gcc compiles them.
bpo=$out/backprop-obj; mkdir -p "$bpo"
for c in backprop facetrain imagenet; do
  gcc -std=gnu89 -O2 -w -c "$ro/backprop/$c.c" -o "$bpo/$c.o" || fail=1
done
build backprop  $ro/backprop  backprop_cuda.cu "$bpo/backprop.o" "$bpo/facetrain.o" "$bpo/imagenet.o"
build hotspot   $ro/hotspot   hotspot.cu
build heartwall $ro/heartwall -I./AVI main.cu AVI/avilib.c AVI/avimod.c
build myocyte   $ro/myocyte   main.cu

pa=$src/gpu-parboil
pcommon="-I$pa/common/include $pa/common/src/parboil_cuda.c"
build cutcp $pa/benchmarks/cutcp/src/cuda $pcommon main.c cutcpu.c cutoff6overlap.cu excl.c output.c readatom.c
# io.cc's readColMajorMatrixFile has no return statement, which current g++ turns into a
# trap or a crash at any -O: a copy with the `return true;` added is compiled instead.
sgo=$out/sgemm-obj; mkdir -p "$sgo"
sed 's|v.pop_back(); // remove the duplicated last element|&\n  return true;|' \
  "$pa/benchmarks/sgemm/src/cuda/io.cc" > "$sgo/io.cc"
g++ -O2 -w -c "$sgo/io.cc" -o "$sgo/io.o" || fail=1
build sgemm $pa/benchmarks/sgemm/src/cuda $pcommon -include "$here/cutil/cxx_iostream.h" main.cu "$sgo/io.o"  # main.cu includes sgemm_kernel.cu
# histo crashes in Parboil's timer library (cudaEventElapsedTime in the CUDA timers, then
# pb_SwitchToSubTimer in the host ones): it gets the host timers, built apart, and its
# sub-timers are compiled out of its own sources.
hio=$out/histo-obj; mkdir -p "$hio"
gcc -O2 -w -c -I"$pa/common/include" "$pa/common/src/parboil.c" -o "$hio/parboil.o" || fail=1
build histo $pa/benchmarks/histo/src/cuda -I"$pa/common/include" -include "$here/cutil/parboil_no_subtimers.h" "$hio/parboil.o" main.cu util.cu histo_final.cu histo_intermediates.cu histo_main.cu histo_prescan.cu

build LPS $src/ispass2009-benchmarks/LPS -I"$here/cutil" -I. laplace3d.cu laplace3d_gold.cpp
exit $fail
