#!/usr/bin/env bash
# Native method world for the unchanged SSA structurizer quote scanner.
set -euo pipefail
cd "$(dirname "$0")/../.."
"${BC2CPP_RUBY:-ruby}" tests/bc2cpp/mrbbc_quote_scan.rb
echo 'PASS mrbbc pathb_quote_scan'
