#!/usr/bin/env bash
# ONNX models through scripts/onnx-veryl.rb, simulated by Verilator and compared with onnxruntime. Skips unless
# scripts/setup-pathb.sh and scripts/setup-veryl.rb have run, verilator is there and $PYTHON (default python3) has the
# onnx, onnxruntime and numpy packages.
set -euo pipefail
here=$(cd "$(dirname "$0")" && pwd)
root=$(cd "$here/../../.." && pwd)
veryl=$root/build/veryl/bin/veryl
python=${PYTHON:-python3}
for need in "$root/build/pathb/cmake/bin/cpfe" "$veryl"; do
  [ -x "$need" ] || { echo "skip: no $need"; exit 0; }
done
command -v verilator >/dev/null || { echo "skip: no verilator"; exit 0; }
"$python" -c 'import numpy, onnx, onnxruntime' 2>/dev/null || { echo "skip: $python has no onnx, onnxruntime or numpy"; exit 0; }
tmp=$(mktemp -d)
trap 'rm -rf "$tmp"' EXIT

# name, M K N, scale and zero point of x, w and y, relu or none. "halves" has a power-of-two scale, so that many sums
# fall exactly between two integers.
while read -r name args; do
  d=$tmp/$name
  mkdir -p "$d/src"
  # shellcheck disable=SC2086
  "$python" "$here/make_model.py" "$d" $args
  ruby "$root/scripts/onnx-veryl.rb" "$d/model.onnx" "$d"
  cp "$d/layer.veryl" "$d/src/"
  printf '[project]\nname = "hls"\nversion = "0.1.0"\n[build]\nsources = ["src"]\ntarget = {type = "directory", path = "target"}\n' >"$d/Veryl.toml"
  (cd "$d" && "$veryl" build --quiet)
  verilator --cc --exe --build -Wno-fatal --top-module hls_onnx_layer --Mdir "$d/obj" -CFLAGS "-I$d -I$here" \
    "$d/target/layer.sv" "$here/tb.cpp" >"$d/verilator.log" 2>&1 || { cat "$d/verilator.log"; exit 1; }
  echo -n "$name: "
  "$d/obj/Vhls_onnx_layer" "$d"
done <<'CASES'
plain  1 64 16  0.02 0   0.01 0  0.5   0  none
relu   1 64 16  0.02 0   0.01 0  0.5   0  relu
zeros  4 16 8   0.03 7   0.02 -3 0.25  11 none
halves 2 32 8   0.25 0   0.5  0  16.0  0  none
CASES
