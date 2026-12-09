#!/usr/bin/env bash
set -euo pipefail
cd "$(dirname "$0")/../../.."
ruby tests/uop/xdna/test_vitisai.rb
