#!/usr/bin/env bash
# Builds build/onnxsim/libnfconnxsim.so: onnxsim's C++ reverse-mode differentiator (graph_grad.cpp, qat_graph_builder.cpp) with the onnx
# it pins and a C ABI shim (scripts/onnxsim/nfc_onnxsim.cpp), for lib/uop/nfcuop_onnxgrad.cpp to dlopen (docs/notes/uop-autodiff.md).
# Needs cmake, a C++17 compiler, git, and the protobuf headers (apt: cmake protobuf-compiler libprotobuf-dev), ~10 min.
# The source is onnxsim master at $onnxsim_rev, with the onnx submodule at the commit that master pins, $onnx_rev. Both are fetched
# by commit hash: git checks every object against its hash, so the commit is the pin (no tarball to verify). Bump both together.
#   JOBS=<n>   build parallelism (default: all cores)
# Prints the path of the library; exits 0 at once when it is already built from these commits.
exec "$(dirname "$0")/setup-onnxsim.rb" "$@"
