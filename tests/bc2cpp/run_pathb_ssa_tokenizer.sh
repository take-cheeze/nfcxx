#!/usr/bin/env bash
# Native method world for the SSA structurizer's complete tokenizer.
set -euo pipefail
cd "$(dirname "$0")/../.."
"${BC2CPP_RUBY:-ruby}" tests/bc2cpp/mrbbc_ssa_tokenizer.rb
echo 'PASS mrbbc pathb_ssa_tokenizer'
