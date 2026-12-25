#!/usr/bin/env bash
# The Core ML back end (lib/uop/nfcuop_coreml.hpp, docs/notes/uop-coreml.md): tests/uop/test_coreml.cpp renders the cases of
# device_cases.hpp with render_coreml, runs them on the CPU in Float32 and on the units of the Neural Engine in Float16, and checks
# operations that Core ML places on the ANE. Off macOS, or without an ANE, those runs are skipped (SKIP), unless UOP_COREML_REQUIRE=1.
# tests/uop/test_ane.cpp does the same for ANEModule, the experimental runtime over the private framework.
#   tests/uop/coreml/run.sh [bench]
# Core ML writes messages on stderr for a model that returns an input, and for one that returns a value twice; both run.
set -euo pipefail
cd "$(dirname "$0")/../../.."
b=$(mktemp -d); trap 'rm -rf "$b"' EXIT

L=(lib/uop/nfcuop.cpp lib/uop/nfcuop_pattern.cpp lib/uop/nfcuop_symbolic.cpp lib/uop/nfcuop_ut.cpp lib/uop/nfcuop_sym_expr.cpp lib/uop/nfcuop_shaping.cpp lib/uop/nfcuop_hir.cpp lib/uop/nfcuop_lower.cpp lib/uop/nfcuop_np.cpp lib/uop/nfcuop_arena.cpp lib/uop/nfcuop_cgen.cpp lib/uop/nfcuop_onnx_import.cpp lib/uop/nfcuop_onnxgrad.cpp lib/uop/nfcuop_ort.cpp lib/uop/nfcuop_tinygrad.cpp lib/uop/nfcuop_coreml.cpp)
c++ -std=c++17 -O1 -Ilib/uop "${L[@]}" tests/uop/test_coreml.cpp -ldl -o "$b/test_coreml"
out=$("$b/test_coreml" "$@") || { echo "$out"; exit 1; }
echo "$out"
c++ -std=c++17 -O1 -Ilib/uop "${L[@]}" lib/uop/nfcuop_ane.cpp tests/uop/test_ane.cpp -ldl -o "$b/test_ane"
out2=$("$b/test_ane" "$@") || { echo "$out2"; exit 1; }
echo "$out2"
out+=$out2
if [[ "$out" == *SKIP* ]] && [ "${UOP_COREML_REQUIRE:-0}" = 1 ]; then exit 1; fi
