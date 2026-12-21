#!/usr/bin/env bash
# Set up the Python + Z3 environment for Path B proof verification (tools/pathb-proof).
set -euo pipefail
root=$(cd "$(dirname "$0")/.." && pwd)
venv=${PATHB_PROOF_VENV:-$root/build/pathb-proof/.venv}

mkdir -p "$(dirname "$venv")"
if command -v uv >/dev/null 2>&1; then
  uv venv "$venv"
  uv pip install --python "$venv/bin/python" z3-solver
else
  python3 -m venv "$venv"
  "$venv/bin/pip" install z3-solver
fi
"$venv/bin/python" -c "import z3; print('pathb-proof: Z3', z3.get_version_string())"
