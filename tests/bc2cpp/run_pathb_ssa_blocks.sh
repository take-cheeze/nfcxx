#!/usr/bin/env bash
# Unchanged SSA phi selection and terminator methods over supplied block statements.
set -euo pipefail
cd "$(dirname "$0")/../.."
"${BC2CPP_RUBY:-ruby}" tests/bc2cpp/mrbbc_ssa_blocks.rb
echo 'PASS mrbbc pathb_ssa_blocks'
