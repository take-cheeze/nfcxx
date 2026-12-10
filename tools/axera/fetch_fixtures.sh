#!/bin/sh
# Fetch tools/axera/fixtures (Pulsar2-compiled .axmodel / .mcode templates, ~85 MB, 2,320 files) from onnx-simplifier,
# where they lived as scripts/axera/fixtures up to the commit below (the last one before the Axera code moved here).
#
#   ONNXSIM=/path/to/onnx-simplifier tools/axera/fetch_fixtures.sh   # from a local checkout (any branch; the commit is
#                                                                     # fetched into it if missing)
#   tools/axera/fetch_fixtures.sh                                     # a blobless sparse clone from GitHub into a temp dir
set -eu
REV=ec4e684ae129bab0659f4f646c4f59e2a3ce37fb
URL=https://github.com/onnxsim/onnxsim.git
DEST=$(cd "$(dirname "$0")" && pwd)/fixtures

if [ -d "$DEST" ] && [ -n "$(ls -A "$DEST")" ]; then
  echo "$DEST already populated" >&2
  exit 0
fi
mkdir -p "$DEST"

if [ -n "${ONNXSIM:-}" ]; then
  repo=$ONNXSIM
  git -C "$repo" cat-file -e "$REV^{commit}" 2>/dev/null || git -C "$repo" fetch origin "$REV"
else
  tmp=$(mktemp -d)
  trap 'rm -rf "$tmp"' EXIT
  git clone -q --filter=blob:none --no-checkout "$URL" "$tmp/onnxsim"
  repo=$tmp/onnxsim
fi
git -C "$repo" archive "$REV" scripts/axera/fixtures | tar -x -C "$DEST" --strip-components=3
echo "$(find "$DEST" -type f | wc -l) fixture files in $DEST"
