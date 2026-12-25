#!/usr/bin/env bash
# The Metal back end (lib/uop/nfcuop_metal.hpp, docs/notes/uop-metal.md): tests/uop/test_metal.cpp renders each case of
# device_cases.hpp with render_metal, with and without the matmul kernels, runs it on the GPU and compares it with the interpreter.
# Without a Metal GPU of Apple silicon the runs are skipped and the rendering still checked, unless UOP_METAL_REQUIRE=1.
#   tests/uop/metal/run.sh [bench]
set -euo pipefail
cd "$(dirname "$0")/../../.."
b=$(mktemp -d); trap 'rm -rf "$b"' EXIT

L=(lib/uop/nfcuop.cpp lib/uop/nfcuop_pattern.cpp lib/uop/nfcuop_symbolic.cpp lib/uop/nfcuop_ut.cpp lib/uop/nfcuop_sym_expr.cpp lib/uop/nfcuop_shaping.cpp lib/uop/nfcuop_hir.cpp lib/uop/nfcuop_lower.cpp lib/uop/nfcuop_np.cpp lib/uop/nfcuop_arena.cpp lib/uop/nfcuop_cgen.cpp lib/uop/nfcuop_onnx_import.cpp lib/uop/nfcuop_onnxgrad.cpp lib/uop/nfcuop_ort.cpp lib/uop/nfcuop_tinygrad.cpp lib/uop/nfcuop_metal.cpp)
c++ -std=c++17 -O1 -Ilib/uop "${L[@]}" tests/uop/test_metal.cpp -ldl -o "$b/test_metal"
out=$("$b/test_metal" "$@") || { echo "$out"; exit 1; }
echo "$out"
if [[ "$out" == *SKIP* ]] && [ "${UOP_METAL_REQUIRE:-0}" = 1 ]; then exit 1; fi
