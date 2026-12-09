#!/usr/bin/env bash
# The OpenCL back end (lib/uop/nfcuop_opencl.hpp, docs/notes/uop-opencl.md): tests/uop/test_opencl.cpp renders each case with
# render_opencl, with and without XMX, runs it on the OpenCL device and compares it with the interpreter (bit for bit where the
# order of operations is the interpreter's). Without an OpenCL GPU it prints SKIP and passes, unless UOP_OPENCL_REQUIRE=1.
# The device: NFCUOP_OPENCL_LIB, NFCUOP_OPENCL_PLATFORM, NFCUOP_OPENCL_DEVICE (an Intel GPU by default); on a machine with several
# Level Zero cards, ZE_AFFINITY_MASK=<n> picks the card.
set -euo pipefail
cd "$(dirname "$0")/../../.."
b=$(mktemp -d); trap 'rm -rf "$b"' EXIT

L=(lib/uop/nfcuop.cpp lib/uop/nfcuop_pattern.cpp lib/uop/nfcuop_symbolic.cpp lib/uop/nfcuop_ut.cpp lib/uop/nfcuop_sym_expr.cpp lib/uop/nfcuop_shaping.cpp lib/uop/nfcuop_hir.cpp lib/uop/nfcuop_lower.cpp lib/uop/nfcuop_np.cpp lib/uop/nfcuop_arena.cpp lib/uop/nfcuop_cgen.cpp lib/uop/nfcuop_onnx_import.cpp lib/uop/nfcuop_onnxgrad.cpp lib/uop/nfcuop_ort.cpp lib/uop/nfcuop_tinygrad.cpp lib/uop/nfcuop_opencl.cpp)
c++ -std=c++17 -O1 -Ilib/uop "${L[@]}" tests/uop/test_opencl.cpp -ldl -o "$b/test_opencl"
out=$("$b/test_opencl")
echo "$out"
if [[ "$out" == SKIP* ]] && [ "${UOP_OPENCL_REQUIRE:-0}" = 1 ]; then exit 1; fi
# the bench builds too (it runs only by hand: bench_onnx model.onnx [dir])
c++ -std=c++17 -O1 -Ilib/uop "${L[@]}" tests/uop/opencl/bench_onnx.cpp -ldl -o "$b/bench_onnx"
