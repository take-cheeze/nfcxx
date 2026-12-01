#!/usr/bin/env bash
# Native parsing/error world for the SSA parser and recursive tree helpers.
set -euo pipefail
cd "$(dirname "$0")/../.."
"${BC2CPP_RUBY:-ruby}" tests/bc2cpp/mrbbc_ssa_parser.rb
echo 'PASS mrbbc pathb_ssa_parser'
