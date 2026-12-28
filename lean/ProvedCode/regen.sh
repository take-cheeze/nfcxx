#!/usr/bin/env bash
# Usage: lean/ProvedCode/regen.sh [--write]
#
# Compile ProvedCode/Fixture.lean with the nfcxx Lean route (Lean 4.14 exporter -> lean_lower -> QBE), cut the unboxed
# entries of the functions listed below out of the module's assembly, normalize them (normalize.rb) and compare them
# with the files under asm/, which the proofs read. --write replaces asm/ (and its MANIFEST) instead of comparing;
# the sha256 pin in ProvedCode/Text.lean must then be updated by hand, and the proofs rebuilt.
#
# Needs: lake/lean 4.14 for nfcxx's lean/ (elan), ruby, a C++ compiler, the QBE of scripts/pathb-cg.rb.
set -euo pipefail
here=$(cd "$(dirname "$0")" && pwd)
root=$(cd "$here/../.." && pwd)
functions="ProvedCode.isSmall ProvedCode.clampAdd"
work=$(mktemp -d "${TMPDIR:-/tmp}/provedcode-regen-XXXXXX")
trap 'rm -rf "$work"' EXIT
mkdir -p "$work/pathb" "$work/asm"
# The fixture is compiled from a copy outside this directory, so that Lean 4.14 does not pick up its lean-toolchain.
cp "$here/ProvedCode/Fixture.lean" "$work/Fixture.lean"
(cd "$root/lean" && LEANPATHB_WORK="$work/pathb" "$root/scripts/lean-pathb-run.sh" -o "$work/fixture.bin" "$work/Fixture.lean" main)
for f in $functions; do
  # Function K of the module is the K-th `(fun NAME` of the dump, counting from 0; its unboxed entry is leanf_K_ub.
  k=$(grep '^(fun ' "$work/pathb/out.lcnf" | grep -n "^(fun $f " | cut -d: -f1)
  [ -n "$k" ] || { echo "regen.sh: $f is not in the module" >&2; exit 1; }
  label="leanf_$((k - 1))_ub"
  ruby "$here/normalize.rb" "$work/pathb/out.s" "$label" > "$work/asm/$label.s"
  echo "$f -> $label"
done
(cd "$work/asm" && sha256sum *.s > MANIFEST)
if [ "${1:-}" = --write ]; then
  rm -f "$here"/asm/*.s
  cp "$work"/asm/*.s "$work/asm/MANIFEST" "$here/asm/"
  echo "asm/ written; MANIFEST sha256: $(sha256sum "$here/asm/MANIFEST" | cut -d' ' -f1)"
else
  diff -r "$work/asm" "$here/asm" && echo "asm/ is what the nfcxx Lean route emits today (after normalize.rb)"
fi
