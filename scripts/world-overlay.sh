#!/usr/bin/env bash
# Builds a world's source tree: the pinned commit of an upstream git checkout, with the world's overlay patches applied.
#
#   scripts/world-overlay.sh UPSTREAM_GIT WORLD_DIR OUT
#
# WORLD_DIR/PIN names the commit. The tree is exported from that commit with git archive, so uncommitted edits in
# UPSTREAM_GIT are not used. WORLD_DIR/overlay/*.patch are applied in name order with patch -p1, strictly (-F0: a hunk
# that needs fuzz or an offset fails). Any patch that does not apply exits 1. The upstream checkout is only read.
set -eu
if [ $# -ne 3 ]; then
  echo "usage: $0 UPSTREAM_GIT WORLD_DIR OUT" >&2
  exit 2
fi
upstream=$1
world=$2
out=$3
pin=$(tr -d '[:space:]' < "$world/PIN")
if ! git -C "$upstream" cat-file -e "$pin^{commit}" 2>/dev/null; then
  echo "world-overlay: the pinned commit $pin is not in $upstream" >&2
  exit 1
fi
rm -rf "$out"
mkdir -p "$out"
git -C "$upstream" archive "$pin" | tar -x -C "$out"
for p in "$world"/overlay/*.patch; do
  [ -e "$p" ] || continue
  if ! patch -p1 -F0 -s --no-backup-if-mismatch -d "$out" < "$p"; then
    echo "world-overlay: $(basename "$p") does not apply to $pin" >&2
    exit 1
  fi
  echo "applied $(basename "$p")"
done
