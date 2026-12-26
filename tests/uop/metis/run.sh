#!/usr/bin/env bash
set -euo pipefail
cd "$(dirname "$0")/../../.."
ruby tests/uop/onnx_graph/test_onnx_graph.rb
ruby tests/uop/voyager_tinyengine/test_voyager_tinyengine.rb
ruby tests/uop/metis/test_metis.rb
ruby tests/uop/metis/test_metis_gen.rb
ruby tests/uop/metis/test_metis_stream.rb
ruby tests/uop/metis/test_metis_onnx.rb
if python3 -c "import onnx, onnxsim" >/dev/null 2>&1; then
  python3 tests/uop/metis/test_onnx_legalize.py
else
  echo "SKIP: test_onnx_legalize.py (onnx/onnxsim not installed)"
fi
