#!/usr/bin/env bash
# The decision framework of uopgen (docs/notes/uop-decide.md): needs ruby and cc; python3 with onnx and onnxruntime and the qemu-hexagon
# toolchain (docs/notes/uop-hexagon-measure.md) make it check more.
set -euo pipefail
cd "$(dirname "$0")/../../.."
ruby tests/uop/decide/test_decide.rb
