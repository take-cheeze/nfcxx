#!/usr/bin/env bash
# Axera AX650 NPU lowering (lib/uop/nfcuop_axera.hpp): ScheduleIR, refusals, quantization, and tile-table predictors.
set -euo pipefail
cd "$(dirname "$0")/../../.."
ruby tests/uop/axera/test_axera.rb
ruby tests/uop/axera/test_axera_golden.rb
b=$(mktemp -d); trap 'rm -rf "$b"' EXIT

L=(lib/uop/nfcuop.cpp lib/uop/nfcuop_pattern.cpp lib/uop/nfcuop_symbolic.cpp lib/uop/nfcuop_ut.cpp lib/uop/nfcuop_sym_expr.cpp lib/uop/nfcuop_shaping.cpp lib/uop/nfcuop_hir.cpp lib/uop/nfcuop_lower.cpp lib/uop/nfcuop_np.cpp lib/uop/nfcuop_arena.cpp lib/uop/nfcuop_cgen.cpp lib/uop/nfcuop_onnx_import.cpp lib/uop/nfcuop_onnxgrad.cpp lib/uop/nfcuop_ort.cpp lib/uop/nfcuop_tinygrad.cpp lib/uop/nfcuop_axera.cpp)
c++ -std=c++17 -Wall -Wextra -O1 -Ilib/uop "${L[@]}" tests/uop/test_axera.cpp -o "$b/test_axera" -ldl
"$b/test_axera"
