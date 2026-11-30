#!/usr/bin/env bash
# Native SSA type-zero helpers, including their uncaught Refused error paths.
set -euo pipefail
cd "$(dirname "$0")/../.."
"${BC2CPP_RUBY:-ruby}" tests/bc2cpp/mrbbc_ssa_types.rb
echo 'PASS mrbbc pathb_ssa_types'
