#!/usr/bin/env bash
# Native method world for the SSA structurizer's dominator helpers (dominators and dominates?).
set -euo pipefail
cd "$(dirname "$0")/../.."
"${BC2CPP_RUBY:-ruby}" tests/bc2cpp/mrbbc_ssa_dominators.rb
echo 'PASS mrbbc pathb_ssa_dominators'
