#!/usr/bin/env bash
# SYCL tests (lib/sycl, docs/notes/sycl-webgpu.md).
#   host path     each program builds with g++ and with nfcxx (--cpu) and prints its "ok" line.
#   OpenCL path   scripts/sycl-build.rb --backend=opencl: the Kernel-capability SPIR-V on an Intel GPU (rt_opencl.hpp).
#   Level Zero    scripts/sycl-build.rb --backend=level-zero: the same SPIR-V through the Level Zero API (rt_level_zero.hpp).
#   WebGPU path   scripts/sycl-build.rb compiles the device pass (WGSL) and the host side with nfcxx; the program runs the
#                 kernels through tests/sycl/server.cjs (Chromium's WebGPU: a GPU, or SwiftShader without one).
#                 Needs the Path B harness (scripts/setup-pathb.sh), the nfcxx build (setup-edg.sh), node,
#                 Playwright and a Chromium with WebGPU. The WebGPU part skips (exit 0) when one is missing.
# Programs:  pass: prints "NAME ok";  trap: the run fails with exit 71 and says why;  refuse: the device compile exits 3.
set -uo pipefail
cd "$(dirname "$0")"
root=$(cd ../.. && pwd)
. "$root/scripts/oneapi-env.sh"   # LD_LIBRARY_PATH (the oneAPI runtime) and OPENCL_INCLUDE
out=$(mktemp -d)
trap 'rm -rf "$out"' EXIT
fail=0
nfcxx=$root/nfcxx
have_nfcxx=0
[ -x "$root/build/edg/bin/eccp" ] && have_nfcxx=1

# The builds dominate the time (a device compile is ~20 s, one core each), so every section builds its programs in parallel
# first and then runs them one by one in the listed order (the output reads as before). sycl-build.rb keys its intermediates
# on the -o path, so concurrent builds do not share files. SYCL_JOBS overrides the width (default: the core count).
sycl_jobs=${SYCL_JOBS:-$(nproc 2>/dev/null || echo 4)}
# prebuild FN PREFIX NAME...: runs "FN NAME" for each NAME (at most $sycl_jobs at once) and keeps its exit status in
# $out/PREFIXNAME.brc; a NAME that already has one is not built again
prebuild() {
  local fn=$1 pre=$2 t; shift 2
  for t in "$@"; do
    [ -n "$t" ] && [ ! -e "$out/$pre$t.brc" ] || continue
    while [ "$(jobs -rp | wc -l)" -ge "$sycl_jobs" ]; do sleep 0.05; done
    ( "$fn" "$t"; echo $? > "$out/$pre$t.brc" ) &
  done
  wait
}
built() { [ "$(cat "$out/$1.brc" 2>/dev/null)" = 0 ]; }
# no_runtime BIN PATTERN: BIN exits 70 with PATTERN on stderr (the device API or a device is missing); the probe that decides
# whether a section builds the rest of its programs
no_runtime() { "$1" > /dev/null 2> "$1.probe.err"; [ $? = 70 ] && grep -qE "$2" "$1.probe.err"; }

# ---- host path
host_tests=(vecadd saxpy2d reduce bytes chain matmul usm usm_ptr tables libm groups barvar atomics redcustom double copysign slices mulhi std_array bool_to_float static_closure calculate_offset vec_half half2_ops fnptr_template_arg this_work_item math_extra math_extra_f64 fattn_shim fnptr_constexpr vec_array_init host_only_reach usm_align big_tables kernel_properties bf16_to_half)
hgbuild() { "$root/scripts/sycl-build.rb" --cpu "$1.cpp" -o "$out/$1.g++" > "$out/$1.g++.log" 2>&1; }
hnbuild() { "$root/scripts/sycl-build.rb" --cpu --cxx="$nfcxx" "$1.cpp" -o "$out/$1.nfcxx" > "$out/$1.nfcxx.log" 2>&1; }
prebuild hgbuild hg_ "${host_tests[@]}"
# redcustom has a volatile store in a kernel: the qbe backend cannot compile it for the host path (cproc), the WebGPU path never does
[ $have_nfcxx = 1 ] && prebuild hnbuild hn_ "${host_tests[@]/redcustom}"
for t in "${host_tests[@]}"; do
  want="$t ok"
  if built "hg_$t" && [ "$("$out/$t.g++" | tail -1)" = "$want" ]; then
    echo "host g++   $t: ok"
  else
    echo "host g++   $t: FAIL"; tail -3 "$out/$t.g++.log"; fail=1
  fi
  if [ $have_nfcxx = 1 ] && [ "$t" != redcustom ]; then
    if built "hn_$t" && [ "$("$out/$t.nfcxx" | tail -1)" = "$want" ]; then
      echo "host nfcxx $t: ok"
    else
      echo "host nfcxx $t: FAIL"; tail -3 "$out/$t.nfcxx.log"; fail=1
    fi
  fi
done

# ---- Vulkan path (scripts/pathb-spirv-emit.rb, lib/sycl/include/sycl/rt_vulkan.hpp): the same programs on a Vulkan compute
# device (lavapipe in CI; any device with bufferDeviceAddress, Int64, Float64 and the Vulkan memory model). Skips when the
# loader, spirv-val or a device is missing.
vk_ok=0
libvk=$(ldconfig -p 2>/dev/null | grep libvulkan || true)
if [ $have_nfcxx = 1 ] && command -v spirv-val >/dev/null && [ -n "$libvk" ]; then vk_ok=1; fi
if [ $vk_ok = 1 ]; then
  vkbuild() { "$root/scripts/sycl-build.rb" --backend=vulkan --cxx="$nfcxx" "$1.cpp" -o "$out/vk_$1" > "$out/vk_$1.log" 2>&1; }
  vkprobe=1
  vk_tests=(vecadd saxpy2d reduce bytes chain matmul usm usm_ptr tables libm groups barvar atomics redcustom double copysign slices mulhi std_array bool_to_float static_closure vulkan_slab calculate_offset usm_align slab_inner slab_wide big_tables wgs_share wgs_storage_class wgs_disjoint wgs_fnptr wgs_thread)
  prebuild vkbuild vk_ vecadd
  no_runtime "$out/vk_vecadd" "Vulkan runtime" || prebuild vkbuild vk_ "${vk_tests[@]}" trap_div
  for t in "${vk_tests[@]}"; do
    if ! built vk_$t; then echo "vulkan     $t: FAIL (build)"; grep -v prelinker "$out/vk_$t.log" | head -3; fail=1; continue; fi
    "$out/vk_$t" > "$out/vk_$t.out" 2> "$out/vk_$t.err"; rc=$?
    if [ $rc = 70 ] && [ $t = vecadd ] && grep -q "Vulkan runtime" "$out/vk_$t.err"; then vkprobe=0; break; fi  # only the probe: later, it is a failure
    if [ "$(tail -1 "$out/vk_$t.out")" = "$t ok" ]; then echo "vulkan     $t: ok"; else echo "vulkan     $t: FAIL (exit $rc)"; cat "$out/vk_$t.err" "$out/vk_$t.out" | tail -3; fail=1; fi
  done
  if [ $vkprobe = 0 ]; then
    echo "SKIP: vulkan: no usable Vulkan device ($(head -c 120 "$out/vk_vecadd.err" 2>/dev/null))"
  else
    if built vk_trap_div; then
      "$out/vk_trap_div" > /dev/null 2> "$out/vk_trap_div.err"; rc=$?
      if [ $rc = 71 ] && grep -q "division by zero" "$out/vk_trap_div.err"; then echo "vulkan     trap_div: trapped (exit 71)"; else echo "vulkan     trap_div: FAIL (exit $rc)"; cat "$out/vk_trap_div.err"; fail=1; fi
    else echo "vulkan     trap_div: FAIL (build)"; fail=1; fi
  fi
else
  echo "SKIP: vulkan: needs the nfcxx build, spirv-val and libvulkan"
fi

# ---- OpenCL path (scripts/pathb-spirv-emit.rb --kernel-cl, lib/sycl/include/sycl/rt_opencl.hpp): the same programs on an Intel
# GPU through OpenCL (SPIR-V 1.2 with the OpenCL 2.2 memory model, the heap in shared USM, the local size in specialization
# constants). Skips when the OpenCL headers, the ICD loader, spirv-val or a usable device is missing. The host is g++ (the
# runtime is plain C++ over the OpenCL C API).
cl_inc=${OPENCL_INCLUDE:-}
cl_ok=0
if command -v spirv-val >/dev/null && [ -f "$cl_inc/CL/cl.h" ] && [ -e /usr/lib/x86_64-linux-gnu/libOpenCL.so.1 ]; then cl_ok=1; fi
if [ $cl_ok = 1 ]; then
  clbuild() { OPENCL_INCLUDE=$cl_inc "$root/scripts/sycl-build.rb" --backend=opencl "$1.cpp" -o "$out/cl_$1" > "$out/cl_$1.log" 2>&1; }
  clprobe=1
  cl_tests=(vecadd saxpy2d reduce bytes chain matmul usm usm_ptr tables libm groups barvar atomics redcustom double copysign slices mulhi std_array subgroup_xor bool_to_float static_closure calculate_offset vec_half half2_ops fnptr_template_arg this_work_item math_extra math_extra_f64 fnptr_constexpr vec_array_init host_only_reach wgs_share subgroup_reduce_logical local_id_2d fattn_denominator_single_key sg_barrier_scope wgs_storage_class fence usm_align compute_units partial_subgroup slab_inner slab_wide dispatch_cost big_tables kernel_properties bf16_to_half wgs_disjoint wgs_fnptr subgroup32)
  prebuild clbuild cl_ vecadd
  no_runtime "$out/cl_vecadd" "OpenCL runtime" || prebuild clbuild cl_ "${cl_tests[@]}" trap_div
  for t in "${cl_tests[@]}"; do
    if ! built cl_$t; then echo "opencl    $t: FAIL (build)"; grep -v prelinker "$out/cl_$t.log" | head -3; fail=1; continue; fi
    "$out/cl_$t" > "$out/cl_$t.out" 2> "$out/cl_$t.err"; rc=$?
    if [ $rc = 70 ] && [ $t = vecadd ] && grep -q "OpenCL runtime" "$out/cl_$t.err"; then clprobe=0; break; fi  # only the probe: later, it is a failure
    if [ "$(tail -1 "$out/cl_$t.out")" = "$t ok" ]; then echo "opencl    $t: ok"; else echo "opencl    $t: FAIL (exit $rc)"; cat "$out/cl_$t.err" "$out/cl_$t.out" | tail -3; fail=1; fi
  done
  if [ $clprobe = 0 ]; then
    echo "SKIP: opencl: no usable OpenCL device ($(head -c 120 "$out/cl_vecadd.err" 2>/dev/null))"
  elif built cl_trap_div; then
    "$out/cl_trap_div" > /dev/null 2> "$out/cl_trap_div.err"; rc=$?
    if [ $rc = 71 ] && grep -q "division by zero" "$out/cl_trap_div.err"; then echo "opencl    trap_div: trapped (exit 71)"; else echo "opencl    trap_div: FAIL (exit $rc)"; cat "$out/cl_trap_div.err"; fail=1; fi
  else echo "opencl    trap_div: FAIL (build)"; fail=1; fi
  # --no-div-trap: the same division runs to the end (the divisor is 1 where it is undefined, as on a GPU)
  if [ $clprobe = 1 ]; then
    if OPENCL_INCLUDE=$cl_inc "$root/scripts/sycl-build.rb" --backend=opencl --no-div-trap trap_div.cpp -o "$out/cl_ndt" > "$out/cl_ndt.log" 2>&1 &&
       [ "$("$out/cl_ndt" 2>&1 | tail -1)" = "trap_div finished" ]; then echo "opencl    trap_div --no-div-trap: ok"
    else echo "opencl    trap_div --no-div-trap: FAIL"; tail -3 "$out/cl_ndt.log"; fail=1; fi
  fi
  # the barrier scopes in the module of sg_barrier_scope (built above): group_barrier(sub_group) is
  # OpControlBarrier(Subgroup, Subgroup, ...), group_barrier(group) keeps OpControlBarrier(Workgroup, Workgroup, ...)
  if [ -s "$out/cl_sg_barrier_scope.cl.spv" ] && command -v spirv-dis >/dev/null; then
    spirv-dis "$out/cl_sg_barrier_scope.cl.spv" -o "$out/cl_sg_barrier_scope.dis"
    sgb=$(grep -cE 'OpControlBarrier %uint_3 %uint_3 ' "$out/cl_sg_barrier_scope.dis"); wgb=$(grep -cE 'OpControlBarrier %uint_2 %uint_2 ' "$out/cl_sg_barrier_scope.dis")
    if [ "$sgb" = 1 ] && [ "$wgb" = 1 ]; then echo "opencl    sg_barrier_scope module: Subgroup and Workgroup scopes ok"
    else echo "opencl    sg_barrier_scope module: FAIL (Subgroup barriers $sgb, Workgroup barriers $wgb; want 1 and 1)"; fail=1; fi
  else echo "opencl    sg_barrier_scope module: FAIL (no module or no spirv-dis)"; fail=1; fi
  # the storage class of the work-group statics: the static-using module has a Workgroup-storage variable and its accesses go
  # to it (wgs_storage_class); a module without statics (vecadd) has none
  if [ -s "$out/cl_wgs_storage_class.cl.spv" ] && command -v spirv-dis >/dev/null; then
    spirv-dis "$out/cl_wgs_storage_class.cl.spv" -o "$out/cl_wgs_storage_class.dis"
    wgv=$(grep -cE 'OpVariable %_ptr_Workgroup_[^ ]+ Workgroup$' "$out/cl_wgs_storage_class.dis"); wga=$(grep -c 'OpAccessChain %_ptr_Workgroup_uint' "$out/cl_wgs_storage_class.dis")
    if [ "$wgv" -ge 1 ] && [ "$wga" -ge 1 ]; then echo "opencl    wgs_storage_class module: $wgv Workgroup variable(s), $wga accesses ok"
    else echo "opencl    wgs_storage_class module: FAIL (Workgroup variables $wgv, accesses $wga)"; fail=1; fi
  else echo "opencl    wgs_storage_class module: FAIL (no module or no spirv-dis)"; fail=1; fi
  if [ -s "$out/cl_vecadd.cl.spv" ] && command -v spirv-dis >/dev/null; then
    spirv-dis "$out/cl_vecadd.cl.spv" -o "$out/cl_vecadd.dis"
    wgv0=$(grep -cE 'OpVariable %_ptr_Workgroup_[^ ]+ Workgroup$' "$out/cl_vecadd.dis")
    if [ "$wgv0" = 0 ]; then echo "opencl    vecadd module (no statics): no Workgroup variable ok"
    else echo "opencl    vecadd module (no statics): FAIL ($wgv0 Workgroup variables)"; fail=1; fi
  fi
else
  echo "SKIP: opencl: needs spirv-val, the OpenCL headers (OPENCL_INCLUDE) and libOpenCL.so.1"
fi

# ---- closure names (closure_name.cpp, OpenCL): a kernel closure in a translation unit whose module id falls back to the
# working directory (the ggml-sycl dpct helper leaves the TU without a candidate). The device pass and the host build must
# name the closure alike. Needs GGML_SRC (the llama.cpp ggml-sycl source directory, which holds dpct/helper.hpp); skips without it.
ggml_src=${GGML_SRC:-/home/takecheeze/dev/llm/llama.cpp/ggml/src/ggml-sycl}
if [ $cl_ok = 1 ] && [ -f "$ggml_src/dpct/helper.hpp" ]; then
  if OPENCL_INCLUDE=$cl_inc "$root/scripts/sycl-build.rb" --backend=opencl -DCLOSURE_NAME_DPCT -I"$ggml_src" -I"$root/lib/sycl-ggml" \
      closure_name.cpp -o "$out/cl_closure_name" > "$out/cl_closure_name.log" 2>&1 \
     && [ "$("$out/cl_closure_name" | tail -1)" = "closure_name ok" ]; then
    echo "opencl    closure_name: ok"
  else
    echo "opencl    closure_name: FAIL"; grep -v prelinker "$out/cl_closure_name.log" | tail -3; fail=1
  fi
elif [ $cl_ok = 1 ]; then
  echo "SKIP: closure_name: needs GGML_SRC/dpct/helper.hpp (the ggml-sycl source directory)"
fi

# ---- Level Zero path (scripts/pathb-spirv-emit.rb --kernel-cl, lib/sycl/include/sycl/rt_level_zero.hpp): the same module as the
# OpenCL path, run on an Intel GPU through the Level Zero API (the heap in shared USM with atomics, the local size in
# specialization constants, one immediate command list). Skips when the Level Zero headers, the loader, spirv-val or a usable
# device is missing. The host is the default compiler (the runtime is plain C++ over ze_api.h).
lz_ok=0
if command -v spirv-val >/dev/null && [ -f /usr/include/level_zero/ze_api.h ] && [ -e /usr/lib/x86_64-linux-gnu/libze_loader.so.1 ]; then lz_ok=1; fi
if [ $lz_ok = 1 ]; then
  lzbuild() { "$root/scripts/sycl-build.rb" --backend=level-zero "$1.cpp" -o "$out/lz_$1" > "$out/lz_$1.log" 2>&1; }
  lzprobe=1
  lz_tests=(vecadd saxpy2d reduce bytes chain matmul usm usm_ptr tables libm groups barvar atomics redcustom double copysign slices mulhi std_array subgroup_xor bool_to_float static_closure calculate_offset vec_half half2_ops fnptr_template_arg this_work_item math_extra math_extra_f64 fnptr_constexpr vec_array_init host_only_reach wgs_share subgroup_reduce_logical local_id_2d fattn_denominator_single_key sg_barrier_scope wgs_storage_class usm_align compute_units partial_subgroup slab_inner slab_wide dispatch_cost big_tables kernel_properties bf16_to_half wgs_disjoint wgs_fnptr subgroup32 big_usm)
  prebuild lzbuild lz_ vecadd
  no_runtime "$out/lz_vecadd" "Level Zero runtime" || prebuild lzbuild lz_ "${lz_tests[@]}" trap_div
  for t in "${lz_tests[@]}"; do
    if ! built lz_$t; then echo "level-zero $t: FAIL (build)"; grep -v prelinker "$out/lz_$t.log" | head -3; fail=1; continue; fi
    "$out/lz_$t" > "$out/lz_$t.out" 2> "$out/lz_$t.err"; rc=$?
    if [ $rc = 70 ] && [ $t = vecadd ] && grep -q "Level Zero runtime" "$out/lz_$t.err"; then lzprobe=0; break; fi  # only the probe: later, it is a failure
    if [ "$(tail -1 "$out/lz_$t.out")" = "$t ok" ]; then echo "level-zero $t: ok"; else echo "level-zero $t: FAIL (exit $rc)"; cat "$out/lz_$t.err" "$out/lz_$t.out" | tail -3; fail=1; fi
  done
  if [ $lzprobe = 0 ]; then
    echo "SKIP: level-zero: no usable Level Zero device ($(head -c 120 "$out/lz_vecadd.err" 2>/dev/null))"
  elif built lz_trap_div; then
    "$out/lz_trap_div" > /dev/null 2> "$out/lz_trap_div.err"; rc=$?
    if [ $rc = 71 ] && grep -q "division by zero" "$out/lz_trap_div.err"; then echo "level-zero trap_div: trapped (exit 71)"; else echo "level-zero trap_div: FAIL (exit $rc)"; cat "$out/lz_trap_div.err"; fail=1; fi
  else echo "level-zero trap_div: FAIL (build)"; fail=1; fi
  if [ $lzprobe = 1 ]; then
    if "$root/scripts/sycl-build.rb" --backend=level-zero --no-div-trap trap_div.cpp -o "$out/lz_ndt" > "$out/lz_ndt.log" 2>&1 &&
       [ "$("$out/lz_ndt" 2>&1 | tail -1)" = "trap_div finished" ]; then echo "level-zero trap_div --no-div-trap: ok"
    else echo "level-zero trap_div --no-div-trap: FAIL"; tail -3 "$out/lz_ndt.log"; fail=1; fi
  fi
else
  echo "SKIP: level-zero: needs spirv-val, the Level Zero headers (/usr/include/level_zero) and libze_loader.so.1"
fi

# ---- Shokado path (scripts/pathb-bento-emit.rb, lib/sycl/include/sycl/rt_shokado.hpp; docs/notes/sycl-shokado.md): the kernels
# lowered to Bento and compiled by Shokado (build/shokado, scripts/setup-shokado.sh) to SPIR-V, run on a Vulkan device (lavapipe
# in CI). Skips when Shokado, the Vulkan loader and headers, spirv-val or a device is missing.
sk_ok=0
if [ $have_nfcxx = 1 ] && [ -x "$root/build/shokado/bin/bto-c" ] && command -v spirv-val >/dev/null && [ -n "$libvk" ] && [ -f /usr/include/vulkan/vulkan.h ]; then sk_ok=1; fi
if [ $sk_ok = 1 ]; then
  skbuild() { "$root/scripts/sycl-build.rb" --backend=shokado --cxx="$nfcxx" "$1.cpp" -o "$out/sk_$1" > "$out/sk_$1.log" 2>&1; }
  skprobe=1
  sk_tests=(vecadd saxpy2d reduce bytes chain matmul usm usm_ptr tables libm groups barvar atomics redcustom slices mulhi std_array calculate_offset usm_align big_tables vulkan_slab slab_inner slab_wide this_work_item fnptr_constexpr fattn_shim host_only_reach half2_ops vec_half kernel_properties fnptr_template_arg local_id_2d dispatch_cost bf16_to_half subgroup_xor subgroup32 partial_subgroup subgroup_reduce_logical fence wgs_share wgs_fnptr sg_barrier_scope fattn_denominator_single_key bool_to_float math_extra static_closure vec_array_init dp4a half2_int4_copy half2_vkq_lanes)
  prebuild skbuild sk_ vecadd
  no_runtime "$out/sk_vecadd" "Shokado runtime: (vkCreate|no Vulkan|no compute)" || prebuild skbuild sk_ "${sk_tests[@]}" trap_div refuse_fnptr_constexpr
  for t in "${sk_tests[@]}"; do
    if ! built sk_$t; then echo "shokado    $t: FAIL (build)"; grep -v prelinker "$out/sk_$t.log" | head -3; fail=1; continue; fi
    "$out/sk_$t" > "$out/sk_$t.out" 2> "$out/sk_$t.err"; rc=$?
    if [ $rc = 70 ] && grep -qE "Shokado runtime: (vkCreate|no Vulkan|no compute)" "$out/sk_$t.err"; then skprobe=0; break; fi
    if [ "$(tail -1 "$out/sk_$t.out")" = "$t ok" ]; then echo "shokado    $t: ok"; else echo "shokado    $t: FAIL (exit $rc)"; cat "$out/sk_$t.err" "$out/sk_$t.out" | tail -3; fail=1; fi
  done
  if [ $skprobe = 0 ]; then
    echo "SKIP: shokado: no usable Vulkan device ($(head -c 120 "$out/sk_vecadd.err" 2>/dev/null))"
  else
    if built sk_trap_div; then
      "$out/sk_trap_div" > /dev/null 2> "$out/sk_trap_div.err"; rc=$?
      if [ $rc = 71 ] && grep -q "division by zero" "$out/sk_trap_div.err"; then echo "shokado    trap_div: trapped (exit 71)"; else echo "shokado    trap_div: FAIL (exit $rc)"; cat "$out/sk_trap_div.err"; fail=1; fi
    else echo "shokado    trap_div: FAIL (build)"; fail=1; fi
    # a refusal: double (Bento has no f64)
    rc=0; "$root/scripts/sycl-build.rb" --backend=shokado --cxx="$nfcxx" refuse_double.cpp -o "$out/sk_refuse_double" > "$out/sk_refuse.log" 2>&1 || rc=$?
    if [ $rc = 3 ] && grep -q "double" "$out/sk_refuse.log"; then echo "shokado    refuse_double: refused (exit 3)"; else echo "shokado    refuse_double: FAIL (exit $rc)"; cat "$out/sk_refuse.log"; fail=1; fi
    # a constexpr function-pointer local reached through a function-pointer template argument: the device pass accepts it
    if built sk_refuse_fnptr_constexpr; then echo "shokado    refuse_fnptr_constexpr: device pass accepted"; else echo "shokado    refuse_fnptr_constexpr: FAIL"; grep -v prelinker "$out/sk_refuse_fnptr_constexpr.log" | tail -3; fail=1; fi
  fi
else
  echo "SKIP: shokado: needs the nfcxx build, build/shokado (scripts/setup-shokado.sh), spirv-val and the Vulkan loader and headers"
fi

# ---- WebGPU path
if [ ! -x "$root/build/pathb/cmake/bin/cpfe" ] || [ $have_nfcxx = 0 ] || ! command -v node >/dev/null || ! node server.cjs --probe >/dev/null 2>&1; then
  echo "SKIP: sycl webgpu: needs the Path B harness, the nfcxx build, node, Playwright and a Chromium with WebGPU"
  exit $fail
fi
export NFCXX_SYCL_NODE=${NFCXX_SYCL_NODE:-node}
build() { "$root/scripts/sycl-build.rb" --cxx="$nfcxx" "$1.cpp" -o "$out/$1" > "$out/$1.log" 2>&1; }
wg_tests=(vecadd saxpy2d reduce bytes chain matmul usm tables libm groups barvar atomics redcustom slices)
prebuild build wg_ "${wg_tests[@]}" trap_div
for t in "${wg_tests[@]}"; do
  if built "wg_$t" && [ "$("$out/$t" 2>"$out/$t.err" | tail -1)" = "$t ok" ]; then
    echo "webgpu     $t: ok"
  else
    echo "webgpu     $t: FAIL"; tail -3 "$out/$t.log" "$out/$t.err" 2>/dev/null; fail=1
  fi
done
# a trap: the kernel divides by zero
if built wg_trap_div; then
  "$out/trap_div" > "$out/trap_div.out" 2> "$out/trap_div.err"; rc=$?
  if [ $rc = 71 ] && grep -q "division by zero" "$out/trap_div.err"; then echo "webgpu     trap_div: trapped (exit 71)"; else echo "webgpu     trap_div: FAIL (exit $rc)"; cat "$out/trap_div.err"; fail=1; fi
else echo "webgpu     trap_div: FAIL (build)"; tail -3 "$out/trap_div.log"; fail=1; fi
# a refusal: double (WebGPU core has no f64; Vulkan has it, see double.cpp)
rc=0; "$root/scripts/sycl-build.rb" --cxx="$nfcxx" refuse_double.cpp -o "$out/refuse_double" > "$out/refuse.log" 2>&1 || rc=$?
if [ $rc = 3 ] && grep -q "double" "$out/refuse.log"; then echo "webgpu     refuse_double: refused (exit 3)"; else echo "webgpu     refuse_double: FAIL (exit $rc)"; cat "$out/refuse.log"; fail=1; fi
# the reproducer of the constexpr function-pointer local (from a template selector) called in a kernel body that a
# function-pointer template argument reaches (fattn-vec.hpp's vec_dot_KQ): the device pass used to refuse the address of the
# selected function ("refused: address of function"); the device emitters fold the stored address into the direct call, so
# the device compile must now succeed (its run is fnptr_constexpr, above).
rc=0; "$root/scripts/sycl-build.rb" --cxx="$nfcxx" refuse_fnptr_constexpr.cpp -o "$out/fnptr_repro" > "$out/fnptr_repro.log" 2>&1 || rc=$?
if [ $rc = 0 ]; then echo "webgpu     refuse_fnptr_constexpr: device pass accepted"; else echo "webgpu     refuse_fnptr_constexpr: FAIL (exit $rc)"; cat "$out/fnptr_repro.log"; fail=1; fi
exit $fail
