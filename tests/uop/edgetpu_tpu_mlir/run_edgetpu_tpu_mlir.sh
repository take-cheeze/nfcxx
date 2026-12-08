#!/usr/bin/env bash
set -euo pipefail
ROOT="$(cd "$(dirname "$0")/../../.." && pwd)"
ruby "$ROOT/tests/uop/edgetpu_tpu_mlir/test_edgetpu_tpu_mlir.rb"
