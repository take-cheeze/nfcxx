#!/usr/bin/env bash
# Native method world: unchanged response/option tokenizer bodies, all layouts and GC modes.
set -euo pipefail
cd "$(dirname "$0")/../.."
"${BC2CPP_RUBY:-ruby}" tests/bc2cpp/mrbbc_driver_tokens.rb
echo 'PASS mrbbc nfcxx_driver_tokens'
