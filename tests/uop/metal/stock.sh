#!/usr/bin/env bash
# The Metal back end beside MPS, MPSGraph, Accelerate and, where Python has it, MLX (docs/notes/uop-metal.md). Not a test: it only times.
#   tests/uop/metal/stock.sh [part of a workload's name]      PYTHON=... for the Python that has mlx and numpy
set -euo pipefail
cd "$(dirname "$0")/../../.."
b=$(mktemp -d); trap 'rm -rf "$b"' EXIT

L=(lib/uop/nfcuop.cpp lib/uop/nfcuop_pattern.cpp lib/uop/nfcuop_symbolic.cpp lib/uop/nfcuop_ut.cpp lib/uop/nfcuop_sym_expr.cpp lib/uop/nfcuop_shaping.cpp lib/uop/nfcuop_hir.cpp lib/uop/nfcuop_lower.cpp lib/uop/nfcuop_np.cpp lib/uop/nfcuop_arena.cpp lib/uop/nfcuop_cgen.cpp lib/uop/nfcuop_onnx_import.cpp lib/uop/nfcuop_onnxgrad.cpp lib/uop/nfcuop_ort.cpp lib/uop/nfcuop_tinygrad.cpp lib/uop/nfcuop_metal.cpp)
clang++ -std=c++17 -O2 -fobjc-arc -Ilib/uop "${L[@]}" tests/uop/metal/bench_stock.mm -framework Foundation -framework Metal -framework MetalPerformanceShaders \
  -framework MetalPerformanceShadersGraph -framework Accelerate -o "$b/bench_stock"
mkdir "$b/data"
"$b/bench_stock" "${1:-}" "$b/data"
if "${PYTHON:-python3}" -c 'import mlx.core, numpy' 2>/dev/null; then "${PYTHON:-python3}" tests/uop/metal/bench_mlx.py "$b/data"
else echo "SKIP MLX: ${PYTHON:-python3} has no mlx"; fi
