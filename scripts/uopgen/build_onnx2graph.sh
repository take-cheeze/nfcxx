#!/usr/bin/env bash
# Builds scripts/uopgen/onnx2graph.cpp with the host g++ into ${1:-build/onnx2graph} (nothing when it is newer than lib/uop and the source).
set -euo pipefail
cd "$(dirname "$0")/../.."
out=${1:-build/onnx2graph}
if [ -x "$out" ] && [ -z "$(find lib/uop scripts/uopgen/onnx2graph.cpp -newer "$out" -type f 2>/dev/null | head -1)" ]; then exit 0; fi
dir=$(mktemp -d); trap 'rm -rf "$dir"' EXIT
lib=(nfcuop nfcuop_pattern nfcuop_symbolic nfcuop_ut nfcuop_sym_expr nfcuop_shaping nfcuop_hir nfcuop_lower nfcuop_arena nfcuop_cgen nfcuop_onnx_import)
for b in "${lib[@]}"; do g++ -std=c++17 -O1 -c -I lib/uop "lib/uop/$b.cpp" -o "$dir/$b.o" & done
wait
mkdir -p "$(dirname "$out")"
g++ -std=c++17 -O1 -I lib/uop scripts/uopgen/onnx2graph.cpp "$dir"/*.o -ldl -o "$out"
