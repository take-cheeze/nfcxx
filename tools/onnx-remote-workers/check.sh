#!/usr/bin/env bash
# Host checks of the device workers, no SDK needed: the Hexagon worker (hexagon/check.sh), the AXCL worker against its
# declaration stub, plamo3_serve (Metis) on a fake card, and the vendored onnxsim transport against its pinned commit (3rd/onnx-remote-transport/check.sh; fetches
# from GitHub unless ONNXSIM_DIR names a checkout, skipped with NO_NETWORK=1).
set -euo pipefail
here=$(cd "$(dirname "$0")" && pwd)
root=$(cd "$here/../.." && pwd)
"$here/hexagon/check.sh"
${CXX:-g++} -std=c++17 -fsyntax-only -Wall -Wextra -I "$root/3rd/onnx-remote-transport" -I "$here/axcl/test/axcl_stub" \
  "$here/axcl/remote_axcl_worker.cpp"
echo "ok   remote_axcl_worker.cpp compiles against axcl/test/axcl_stub"
"$root/tools/metis-llm/plamo3/test/run.sh"
if [ -z "${NO_NETWORK:-}" ] || [ -n "${ONNXSIM_DIR:-}" ]; then "$root/3rd/onnx-remote-transport/check.sh"; fi
