#!/usr/bin/env bash
set -euo pipefail
cd "$(dirname "$0")/../../.."
ruby tests/uop/hexagon_graph/test_dsp_graph.rb
ruby tests/uop/hexagon_graph/test_onnx_dsp.rb
ruby tests/uop/hexagon_graph/test_onnx_dsp_layer.rb
