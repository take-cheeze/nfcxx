#!/usr/bin/env bash
# Typecheck a Lean 4 file (verifying all proofs), export ENTRY_DECL via LeanPathB,
# lower through lean_lower -> pathb-qbe-emit.rb -> QBE -> cc, and run it.
#
# Usage: scripts/lean-pathb-run.sh FILE.lean ENTRY_DECL
set -euo pipefail
if [ "$#" -ne 2 ]; then
  echo "usage: $0 FILE.lean ENTRY_DECL" >&2
  exit 2
fi
src_file=$1
entry=$2
root="$(cd "$(dirname "$0")/.." && pwd)"
qbe=${QBE:-}
[ -n "$qbe" ] || for c in "$root/build/qbe/qbe" "$root/3rd/qbe/qbe"; do [ -x "$c" ] && { qbe=$c; break; }; done
if [ -z "$qbe" ] || [ ! -x "$qbe" ]; then
  echo "error: QBE not found (set QBE=path or build 3rd/qbe/qbe)" >&2
  exit 1
fi

work=$(mktemp -d "${TMPDIR:-/tmp}/lean-pathb-run-XXXXXX")
trap 'rm -rf "$work"' EXIT

(cd "$root/lean" && lake build LeanPathB >/dev/null)
lean_path="$root/lean/.lake/build/lib"

# Typecheck the source (including all proofs/theorems) and export ENTRY_DECL.
cat "$src_file" > "$work/Run.lean"
cat >> "$work/Run.lean" <<EOF

#eval LeanPathB.Export.exportLeanPathB #[\`$entry] "$work/out.lcnf"
EOF
if ! grep -q '^import LeanPathB' "$work/Run.lean"; then
  sed -i '1i import LeanPathB' "$work/Run.lean"
fi

LEAN_PATH="$lean_path" lean "$work/Run.lean" >/dev/null

c++ -std=c++17 -O2 -o "$work/lean_lower" "$root/tools/lean/lean_lower.cpp" "$root/tools/lean/lean_lower_main.cpp"
gmp_cflags=""; gmp_ld=""
if [ "${LEANPATHB_GMP:-1}" != 0 ] && echo '#include <gmp.h>
int main(void){return 0;}' | cc -E - -o /dev/null 2>/dev/null; then
  gmp_cflags="-DLEANRT_HAVE_GMP"; gmp_ld="-lgmp"
fi
cc -std=c99 -O2 $gmp_cflags -c -o "$work/leanrt.o" "$root/tests/lean-pathb/runtime/leanrt.c"
cc -std=c99 -O2 -pthread $gmp_cflags -c -o "$work/driver.o" "$root/tests/lean-pathb/runtime/driver.c"

"$work/lean_lower" "$work/out.lcnf" > "$work/out.ir"
ruby "$root/scripts/pathb-qbe-emit.rb" --inline-copies "$work/out.ir" > "$work/out.ssa"
"$qbe" "$work/out.ssa" > "$work/out.s"
cc -rdynamic -o "$work/out.bin" "$work/out.s" "$work/leanrt.o" "$work/driver.o" $gmp_ld -ldl -pthread -lm
exec "$work/out.bin"
