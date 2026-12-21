#!/usr/bin/env bash
# Build the optional Linux fork server from the existing mrustc objects.
set -euo pipefail
root=$(cd "$(dirname "$0")/.." && pwd)
compiler=${MRUSTC:-$root/build/mrustc/src/bin/mrustc}
out=$(dirname "$compiler")/mrustc-session
src_cpp="$root/scripts/mrustc-session.cpp"
if [ "${FORCE:-0}" != 1 ] && [ -x "$out" ] && [ "$out" -nt "$compiler" ] && [ "$out" -nt "$src_cpp" ] && [ "$out" -nt "$0" ]; then
  exit 0
fi
cd "$(dirname "$compiler")/.."
parse=$(nm -u .obj/main.o | awk '/_Z11Parse_Crate/ {print $NF}')
hir=$(nm -u .obj/ast/crate.o | awk '/_Z15HIR_Deserialise/ {print $NF}')
bind=$(nm -u .obj/main.o | awk '/_Z15ConvertHIR_Bind/ {print $NF}')
drop=$(nm -u .obj/main.o | awk '/_ZN3HIR8CratePtrD1Ev$/ {print $NF}')
visit=$(nm -u .obj/hir_conv/bind.o | awk '/_ZN3HIR7Visitor11visit_crate/ {print $NF}')
sort_impl=$(nm -u .obj/main.o | awk '/ConvertHIR_ResolveUFCS_SortImpls/ {print $NF}')
[[ -n $parse && -n $hir && -n $bind && -n $visit && -n $drop && -n $sort_impl ]] || { echo "Unexpected mrustc symbols" >&2; exit 1; }
"${CXX:-c++}" -std=c++14 -O2 -Isrc/include -Isrc -Itools/common \
  "-DDROP_SYMBOL=\"$drop\"" -Wl,--wrap="$drop" \
  "-DBIND_SYMBOL=\"$bind\"" "-DVISIT_SYMBOL=\"$visit\"" -Wl,--wrap="$bind",--wrap="$visit" \
  "-DSORT_IMPL_SYMBOL=\"$sort_impl\"" -Wl,--wrap="$sort_impl" \
  "-DPARSE_SYMBOL=\"$parse\"" "-DHIR_SYMBOL=\"$hir\"" "$src_cpp" \
  .obj/main.o -Wl,--wrap="$parse",--wrap="$hir",--whole-archive bin/mrustc.a \
  -Wl,--no-whole-archive bin/common_lib.a -lz -s -o "$out"
