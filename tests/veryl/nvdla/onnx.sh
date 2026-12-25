#!/usr/bin/env bash
# scripts/onnx-nvdla.rb on networks that onnxruntime quantized, against onnxruntime: computed on the host in the module's integers (net.cpp), for
# 1, 2 and 4 kernels at a time. onnxruntime scales in float32, so an output may be off by 1, and through several layers by 2 (3 with averages of 4, see
# onnx_models.py, and from onnxsim, which quantizes in front of a Relu too: onnxruntime rounds there, the module does not). Skips unless
# $ONNX_PYTHON (default python3) has onnx and onnxruntime.
#   tests/veryl/nvdla/onnx.sh
set -euo pipefail
here=$(cd "$(dirname "$0")" && pwd)
root=$(cd "$here/../../.." && pwd)
python=${ONNX_PYTHON:-python3}
"$python" -c 'import onnx, onnxruntime' 2>/dev/null || { echo "skip: $python has no onnx or onnxruntime"; exit 0; }
tmp=$(mktemp -d)
trap 'rm -rf "$tmp"' EXIT
"$python" "$here/onnx_models.py" "$tmp/models" >"$tmp/log" 2>&1 || { tail -20 "$tmp/log"; exit 1; }
one() { # directory of a model, kernels at a time
  local to=$1/$2 outs=8192 off=2
  case $1 in */halves-*|*-onnxsim|*-int4) off=3 ;; esac
  [ "$2" != 4 ] || outs=4096
  ruby "$root/scripts/onnx-nvdla.rb" "--kernels=$2" "$1/model.onnx" "$to" >"$to.log" 2>&1 || { cat "$to.log"; return 1; }
  case $1:$2 in *-int4:4) grep -q "true}, " "$to/net.h" || { echo "FAIL: no layer with weights of 4 bits"; return 1; } ;; esac # the last of Layer
  "${CXX:-g++}" -std=c++20 -O2 -w -DEXPECTED -DKERNELS=$2 -DFEATURES=8192 -DWEIGHTS=$((8192 * $2)) -DOPERANDS=128 -DOUTS=$outs -DOFF=$off \
    "-DNET=\"$to/net.h\"" "$here/net.cpp" -o "$to/net"
  "$to/net" "$to" "$1/inputs.bin" "$1/reference.bin" "$to/outputs.bin"
}
status=0 pids=() names=()
for model in "$tmp"/models/*-*/; do
  for n in 1 2 4; do
    names+=("$(basename "$model") $n")
    one "${model%/}" $n >"$tmp/${#pids[@]}.out" 2>&1 &
    pids+=($!)
  done
done
for i in "${!pids[@]}"; do
  wait "${pids[$i]}" || status=1
  echo "${names[$i]}: $(tail -n 1 "$tmp/$i.out")"
done
for model in "$tmp"/models/refused/*.onnx; do
  result=0
  ruby "$root/scripts/onnx-nvdla.rb" "$model" "$tmp/refused" >"$tmp/out" 2>&1 || result=$?
  if [ $result = 3 ]; then echo "ok: $(basename "$model" .onnx): $(cat "$tmp/out")"; else echo "FAIL: $(basename "$model") is not refused"; status=1; fi
done
exit $status
