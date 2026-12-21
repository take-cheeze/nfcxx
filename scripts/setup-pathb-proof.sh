#!/usr/bin/env bash
# Optional: build the Lean 4 kernel (NfcxxIR and nfcxx_ir) for `pathb-proof --lean-kernel`.
# The default self-hosted Ruby prover (`tools/pathb-proof/lib/self_prover.rb`) needs no setup.
set -euo pipefail
root=$(cd "$(dirname "$0")/.." && pwd)
export PATH="$HOME/.elan/bin:$PATH"
if ! command -v lake >/dev/null 2>&1; then
  if [ "${1:-}" = "--lean" ]; then
    echo "setup-pathb-proof: lake (Lean 4) not found; install elan or add lake to PATH" >&2
    exit 1
  fi
  echo "pathb-proof: self-hosted Ruby prover ready (Lean 4 not found; optional --lean-kernel backend unavailable)"
  exit 0
fi
cd "$root/lean"
lake build NfcxxIR nfcxx_ir
echo "pathb-proof: self-hosted Ruby prover and optional Lean 4 kernel ready ($(lake --version | head -n 1))"