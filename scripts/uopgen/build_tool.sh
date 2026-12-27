#!/usr/bin/env bash
# Builds a tool of scripts/uopgen (onnx2graph, onnx2hir, decide_train) with the host g++ against lib/uop into build/<tool> (nothing when it is
# newer than lib/uop and its source). usage: build_tool.sh TOOL [OUT]
set -euo pipefail
cd "$(dirname "$0")/../.."
tool=${1:?usage: build_tool.sh TOOL [OUT]}
out=${2:-build/$tool}
if [ -x "$out" ] && [ -z "$(find lib/uop "scripts/uopgen/$tool.cpp" -newer "$out" -type f 2>/dev/null | head -1)" ]; then exit 0; fi
dir=$(mktemp -d); trap 'rm -rf "$dir"' EXIT
lib=(nfcuop nfcuop_pattern nfcuop_symbolic nfcuop_ut nfcuop_sym_expr nfcuop_shaping nfcuop_hir nfcuop_lower nfcuop_np nfcuop_arena nfcuop_cgen nfcuop_onnx_import nfcuop_onnxgrad nfcuop_ort nfcuop_tinygrad nfcuop_layout nfcuop_layout_avx2 nfcuop_layout_avx512)
for b in "${lib[@]}"; do g++ -std=c++17 -O2 -c -I lib/uop "lib/uop/$b.cpp" -o "$dir/$b.o" & done
wait
mkdir -p "$(dirname "$out")"
# to another name first: several may build one tool at once, and run it
g++ -std=c++17 -O2 -I lib/uop "scripts/uopgen/$tool.cpp" "$dir"/*.o -ldl -o "$out.$$"
mv -f "$out.$$" "$out"
