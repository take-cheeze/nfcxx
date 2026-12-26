#!/usr/bin/env bash
# The engine against the numpy reference on two small random checkpoints, and through citri's server interface. Runs on any Vulkan
# device, Mesa's CPU one too. Usage: test/run.sh [CITRI_LIB]   (the lib directory of a citri checkout; default: the citri gem)
# Skips (exit 0) without the engine's library (build.sh), numpy or citri.
set -uo pipefail
cd "$(dirname "$0")/.."
citri=${1:-}
[ -f build/libnfcllm.so ] || { echo "SKIP: citri-nfcxx: needs build.sh"; exit 0; }
python3 -c 'import numpy' 2> /dev/null || { echo "SKIP: citri-nfcxx: needs numpy"; exit 0; }
ruby ${citri:+-I"$citri"} -e 'require "citri/open_ai"; require "rack"; require "minitest"' 2> /dev/null || { echo "SKIP: citri-nfcxx: needs the gems citri, rack and minitest"; exit 0; }
export NFCXX_VK_ANY_SUBGROUP=${NFCXX_VK_ANY_SUBGROUP:-1}   # the kernels have no warp operations
out=$(mktemp -d); trap 'rm -rf "$out"' EXIT
PYTHONDONTWRITEBYTECODE=1 python3 test/make_checkpoint.py "$out/checkpoints" test/tokenizer.json || exit 1
ruby -Ilib ${citri:+-I"$citri"} test/engine_test.rb "$out/checkpoints"
