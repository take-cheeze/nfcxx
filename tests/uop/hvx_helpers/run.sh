#!/usr/bin/env bash
set -euo pipefail
cd "$(dirname "$0")/../../.."
ruby tests/uop/hvx_helpers/test_hvx_helpers.rb
