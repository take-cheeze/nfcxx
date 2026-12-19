#!/usr/bin/env bash
# Build the optional Linux fork server from the existing mrustc objects.
set -euo pipefail
root=$(cd "$(dirname "$0")/.." && pwd)
compiler=${MRUSTC:-$root/build/mrustc/src/bin/mrustc}
cd "$(dirname "$compiler")/.."
parse=$(nm -u .obj/main.o | awk '/_Z11Parse_Crate/ {print $NF}')
hir=$(nm -u .obj/ast/crate.o | awk '/_Z15HIR_Deserialise/ {print $NF}')
bind=$(nm -u .obj/main.o | awk '/_Z15ConvertHIR_Bind/ {print $NF}')
drop=$(nm -u .obj/main.o | awk '/_ZN3HIR8CratePtrD1Ev$/ {print $NF}')
visit=$(nm -u .obj/hir_conv/bind.o | awk '/_ZN3HIR7Visitor11visit_crate/ {print $NF}')
[[ -n $parse && -n $hir && -n $bind && -n $visit && -n $drop ]] || { echo "Unexpected mrustc symbols" >&2; exit 1; }
"${CXX:-c++}" -std=c++14 -O2 -Isrc/include -Isrc -Itools/common \
  "-DDROP_SYMBOL=\"$drop\"" -Wl,--wrap="$drop" \
  "-DBIND_SYMBOL=\"$bind\"" "-DVISIT_SYMBOL=\"$visit\"" -Wl,--wrap="$bind",--wrap="$visit" \
  "-DPARSE_SYMBOL=\"$parse\"" "-DHIR_SYMBOL=\"$hir\"" "$root/scripts/mrustc-session.cpp" \
  .obj/main.o -Wl,--wrap="$parse",--wrap="$hir",--whole-archive bin/mrustc.a \
  -Wl,--no-whole-archive bin/common_lib.a -lz -s -o bin/mrustc-session
