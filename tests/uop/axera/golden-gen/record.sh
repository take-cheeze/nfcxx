#!/usr/bin/env bash
# Re-records tests/uop/axera/golden.json.gz from the Python originals.
# Usage: ONNXSIM=/path/to/onnx-simplifier tests/uop/axera/golden-gen/record.sh
# Needs onnx-simplifier's Python test dependencies (pytest, onnx, numpy).
set -euo pipefail
export PYTHONHASHSEED=0   # set iteration order in recorded arguments
: "${ONNXSIM:?set ONNXSIM to an onnx-simplifier checkout}"
here=$(cd "$(dirname "$0")" && pwd)
out=$(mktemp -d); trap 'rm -rf "$out"' EXIT
cd "$ONNXSIM"
tests=$(grep -l -E 'tiny_emit|transpose_fields|reducesum_decode' tests/*.py | grep -v hardware)
# shellcheck disable=SC2086
ONNXSIM="$ONNXSIM" REC_OUT="$out" PYTHONPATH="$here" python3 -m pytest -q -p recplugin $tests
ONNXSIM="$ONNXSIM" REC_OUT="$out" python3 "$here/gen_extra.py" "$out"
ONNXSIM="$ONNXSIM" REC_OUT="$out" python3 "$here/gen_transpose.py" "$out"
python3 "$here/pack.py" "$out" "$here/.."
