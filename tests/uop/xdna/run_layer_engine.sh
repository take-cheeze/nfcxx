#!/usr/bin/env bash
set -euo pipefail
ROOT="$(cd "$(dirname "$0")/../../.." && pwd)"
ruby "$ROOT/tests/uop/xdna/test_layer_engine.rb"
