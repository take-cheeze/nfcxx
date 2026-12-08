#!/usr/bin/env bash
set -euo pipefail
cd "$(dirname "$0")/../../.."
ruby tests/uop/hmx/test_hmx_kernels.rb
