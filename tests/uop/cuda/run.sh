#!/usr/bin/env bash
# The CUDA back end (lib/uop/nfcuop_cuda.hpp, docs/notes/uop-cuda.md): tests/uop/cuda/test_cuda.cpp renders each case with
# render_cuda, compiles it with nfcxx (or $NFCUOP_CUDA_CC, e.g. nvcc), runs it on the GPU and compares it with the interpreter.
# Without a CUDA GPU only the rendered programs are checked, unless UOP_CUDA_REQUIRE=1.
set -euo pipefail
cd "$(dirname "$0")/../../.."
b=$(mktemp -d); trap 'rm -rf "$b"' EXIT
L=(nfcuop nfcuop_pattern nfcuop_symbolic nfcuop_ut nfcuop_sym_expr nfcuop_shaping nfcuop_arena nfcuop_cgen nfcuop_cuda)
pids=()
for f in "${L[@]}"; do c++ -std=c++17 -O1 -Ilib/uop -c "lib/uop/$f.cpp" -o "$b/$f.o" & pids+=($!); done
c++ -std=c++17 -O1 -Ilib/uop -Itests/uop/cuda -c tests/uop/cuda/test_cuda.cpp -o "$b/test.o" & pids+=($!)
for p in "${pids[@]}"; do wait "$p"; done
c++ "$b"/*.o -ldl -pthread -o "$b/test_cuda"
rc=0; out=$("$b/test_cuda") || rc=$?
echo "$out"
if [[ "$out" == *SKIP* ]] && [ "${UOP_CUDA_REQUIRE:-0}" = 1 ]; then exit 1; fi
exit $rc
