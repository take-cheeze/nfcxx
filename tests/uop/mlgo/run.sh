#!/usr/bin/env bash
# The fusion policy of uopgen (docs/notes/uop-mlgo.md).
set -euo pipefail
cd "$(dirname "$0")/../../.."
ruby tests/uop/mlgo/test_mlgo.rb
