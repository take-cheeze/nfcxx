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

# name, trials, products a cycle, M K, scale and zero point of x, then a layer each: N,WS,WZ,YS,YZ,relu|none. "halves" has a power-of-two
# scale, so that many sums fall exactly between two integers. "mnist" has the sizes of a digit classifier (784-32-10)
# and random weights: it recognizes nothing.
while read -r name trials lanes args; do
  d=$tmp/$name
  mkdir -p "$d/src"
  # shellcheck disable=SC2086
  "$python" "$here/make_model.py" "$d" "$trials" $args
  ruby "$root/scripts/onnx-veryl.rb" --lanes="$lanes" "$d/model.onnx" "$d"
  cp "$d/model.veryl" "$d/src/"
  printf '[project]\nname = "hls"\nversion = "0.1.0"\n[build]\nsources = ["src"]\ntarget = {type = "directory", path = "target"}\n' >"$d/Veryl.toml"
  (cd "$d" && "$veryl" build --quiet)
  verilator --cc --exe --build -Wno-fatal --top-module hls_onnx_model --Mdir "$d/obj" -CFLAGS "-I$d -I$here" \
    "$d/target/model.sv" "$here/tb.cpp" >"$d/verilator.log" 2>&1 || { cat "$d/verilator.log"; exit 1; }
  echo -n "$name: "
  "$d/obj/Vhls_onnx_model" "$d" "$trials"
done <<'CASES'
plain  100 1  1 64   0.02 0  16,0.01,0,0.5,0,none
relu   100 1  1 64   0.02 0  16,0.01,0,0.5,0,relu
zeros  100 1  4 16   0.03 7  8,0.02,-3,0.25,11,none
halves 100 1  2 32   0.25 0  8,0.5,0,16.0,0,none
mlp    100 1  1 64   0.02 0  32,0.01,0,0.5,0,relu  10,0.01,0,0.5,0,none
mlpz   100 1  3 24   0.03 5  12,0.02,-2,0.5,-9,relu  6,0.01,4,0.3,7,none
three  100 1  2 16   0.02 0  12,0.01,0,0.1,0,relu  8,0.02,0,0.3,0,relu  4,0.02,0,0.3,0,none
mnist  10  1  1 784  0.02 0  32,0.01,0,1.5,0,relu  10,0.01,0,0.5,0,none
relu8  100 8  1 64   0.02 0  16,0.01,0,0.5,0,relu
mlpz2  100 2  3 24   0.03 5  12,0.02,-2,0.5,-9,relu  6,0.01,4,0.3,7,none
three4 100 4  2 16   0.02 0  12,0.01,0,0.1,0,relu  8,0.02,0,0.3,0,relu  4,0.02,0,0.3,0,none
mnist8 10  8  1 784  0.02 0  32,0.01,0,1.5,0,relu  10,0.01,0,0.5,0,none
CASES
