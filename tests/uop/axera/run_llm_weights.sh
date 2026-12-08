#!/usr/bin/env bash
set -euo pipefail
cd "$(dirname "$0")/../../.."
ruby tests/uop/axera/test_llm_weights.rb
