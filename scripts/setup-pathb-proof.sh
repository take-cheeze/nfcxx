#!/usr/bin/env bash
# Build the Lean 4 kernel (NfcxxIR and nfcxx_ir) used by scripts/pathb-proof.
set -euo pipefail
root=$(cd "$(dirname "$0")/.." && pwd)
export PATH="$HOME/.elan/bin:$PATH"
if ! command -v lake >/dev/null 2>&1; then
  echo "setup-pathb-proof: lake (Lean 4) not found; install elan or add lake to PATH" >&2
  exit 1
fi
cd "$root/lean"
lake build NfcxxIR nfcxx_ir
echo "pathb-proof: Lean 4 kernel ready ($(lake --version | head -n 1))"
