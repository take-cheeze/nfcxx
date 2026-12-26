#!/usr/bin/env bash
# The CUDA back end (lib/uop/nfcuop_cuda.hpp, docs/notes/uop-cuda.md): tests/uop/cuda/test_cuda.cpp renders each case with
# render_cuda, compiles it with nfcxx (or $NFCUOP_CUDA_CC, e.g. nvcc), runs it on the GPU and compares it with the interpreter.
# test_custom.cpp does the same for graphs with custom operators and the tensor cores' product (docs/notes/uop-custom-ops.md).
# Without a CUDA GPU only the rendered programs are checked, unless UOP_CUDA_REQUIRE=1.
set -euo pipefail
cd "$(dirname "$0")/../../.."
b=$(mktemp -d); trap 'rm -rf "$b"' EXIT
L=(nfcuop nfcuop_pattern nfcuop_symbolic nfcuop_ut nfcuop_sym_expr nfcuop_shaping nfcuop_arena nfcuop_cgen nfcuop_cuda
   nfcuop_hir nfcuop_lower nfcuop_onnx_import nfcuop_custom nfcuop_cuda_graph nfcuop_tensor_core nfcuop_tensor_core_cuda)
pids=()
for f in "${L[@]}"; do c++ -std=c++17 -O1 -Ilib/uop -c "lib/uop/$f.cpp" -o "$b/$f.o" & pids+=($!); done
for t in test_cuda test_custom; do c++ -std=c++17 -O1 -Ilib/uop -Itests/uop/cuda -c tests/uop/cuda/$t.cpp -o "$b/$t.o" & pids+=($!); done
for p in "${pids[@]}"; do wait "$p"; done
rc=0; out=
for t in test_cuda test_custom; do
  c++ "$b"/nfcuop*.o "$b/$t.o" -ldl -pthread -o "$b/$t"
  r=$("$b/$t") || rc=$?
  out+=$r$'\n'
done
echo "$out"
if [[ "$out" == *SKIP* ]] && [ "${UOP_CUDA_REQUIRE:-0}" = 1 ]; then exit 1; fi
exit $rc
