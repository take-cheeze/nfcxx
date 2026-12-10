#!/usr/bin/env bash
# Builds libnfcuop.so: the C API of lib/uop/nfcuop_capi.cpp (an ONNX model rendered with render_opencl and run on the caller's
# OpenCL device buffers), what onnxsim's layer-wise trainer loads with --backend nfcuop (NFCUOP_LIB=<path>).
#   tools/nfcuop-capi.sh [out.so]          (default build/libnfcuop.so)
set -euo pipefail
cd "$(dirname "$0")/.."
out=${1:-build/libnfcuop.so}
mkdir -p "$(dirname "$out")"
o=$(mktemp -d); trap 'rm -rf "$o"' EXIT
L=(nfcuop nfcuop_pattern nfcuop_symbolic nfcuop_ut nfcuop_sym_expr nfcuop_shaping nfcuop_hir nfcuop_lower nfcuop_np nfcuop_arena nfcuop_cgen nfcuop_onnx_import nfcuop_onnxgrad nfcuop_ort nfcuop_tinygrad nfcuop_opencl nfcuop_capi)
printf '%s\n' "${L[@]}" | xargs -P "$(nproc)" -I{} c++ -std=c++17 -O2 -fPIC -Ilib/uop -c "lib/uop/{}.cpp" -o "$o/{}.o"
c++ -shared "$o"/*.o -ldl -o "$out"
echo "$out"
