#!/usr/bin/env bash
# A library crate's monomir dump (mrustc -C codegen-type=monomir --crate-type rlib writes LIB.rlib.mir) through nfcxx's
# monomir route: scripts/monomir-to-pathb.rb --lib, then the SSA route (scripts/pathb-ssa-build, QBE) to an object that
# stands for the crate's gcc-built LIB.rlib.o. See docs/notes/mrustc-monomir.md.
#   scripts/monomir-lib.sh LIB.rlib.mir -o OUT.o [--linkage C_OBJ]
#   --linkage C_OBJ  the C route's object of the same crate: each definition takes its linkage there (global, weak or
#                    local), so that OUT.o replaces C_OBJ in a link. Without it every definition is weak.
# Exit status: 0 the object has every function; 3 it was written without the functions pathb-ssa-build refused (listed on
# stderr); 1 failure (no object).
set -uo pipefail
root=$(cd "$(dirname "$0")/.." && pwd)
mir="" out="" cobj=""
while [ $# -gt 0 ]; do
  case $1 in
    -o) out=${2:?-o needs a file}; shift 2 ;;
    --linkage) cobj=${2:?--linkage needs an object}; shift 2 ;;
    *) mir=$1; shift ;;
  esac
done
[ -n "$mir" ] && [ -n "$out" ] || { echo "usage: scripts/monomir-lib.sh LIB.rlib.mir -o OUT.o [--linkage C_OBJ]" >&2; exit 2; }
base=${out%.o}
link=()
if [ -n "$cobj" ]; then
  nm -P --defined-only "$cobj" > "$base.syms" || { echo "monomir-lib: nm $cobj failed" >&2; exit 1; }
  link=(--linkage "$base.syms")
fi
ruby "$root/scripts/monomir-to-pathb.rb" --lib "${link[@]}" "$mir" "$base.ir" || { echo "monomir-lib: monomir-to-pathb failed" >&2; exit 1; }
sed -i 's/__DOLLAR__/$/g' "$base.ir"
"$root/scripts/pathb-ssa-build" -o "$base.s" "$base.ir"
rc=$?
[ $rc -eq 0 ] || [ $rc -eq 3 ] || { echo "monomir-lib: pathb-ssa-build failed" >&2; exit 1; }
# QBE escapes the $ of mrustc's hashed names (_x24_); the assembler takes it as is.
sed -i 's/_x24_/$/g' "$base.s"
as "$base.s" -o "$out" || { echo "monomir-lib: as failed" >&2; exit 1; }
exit $rc
