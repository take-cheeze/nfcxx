#!/usr/bin/env bash
# Build the optional Linux helpers from the existing mrustc objects: the fork server
# (bin/mrustc-session) and, on x86-64, the compiler that starts from a saved image of
# the bound standard library (bin/mrustc-snapshot, see scripts/mrustc-snapshot.cpp).
set -euo pipefail
root=$(cd "$(dirname "$0")/.." && pwd)
compiler=${MRUSTC:-$root/build/mrustc/src/bin/mrustc}
out=$(dirname "$compiler")/mrustc-session
snapshot=$(dirname "$compiler")/mrustc-snapshot
src_cpp="$root/scripts/mrustc-session.cpp"
snapshot_cpp="$root/scripts/mrustc-snapshot.cpp"
shared="$root/scripts/mrustc-prebind.hpp"
fresh() {
  [ "${FORCE:-0}" != 1 ] && [ -x "$1" ] && [ "$1" -nt "$compiler" ] && [ "$1" -nt "$2" ] && [ "$1" -nt "$shared" ] && [ "$1" -nt "$0" ]
}
want_snapshot=0
[[ $(uname -s) == Linux && $(uname -m) == x86_64 ]] && want_snapshot=1
if fresh "$out" "$src_cpp" && { [ "$want_snapshot" = 0 ] || fresh "$snapshot" "$snapshot_cpp"; }; then
  exit 0
fi
cd "$(dirname "$compiler")/.."
parse=$(nm -u .obj/main.o | awk '/_Z11Parse_Crate/ {print $NF}')
hir=$(nm -u .obj/ast/crate.o | awk '/_Z15HIR_Deserialise/ {print $NF}')
name=$(nm -u .obj/ast/crate.o | awk '/_Z24HIR_Deserialise_JustName/ {print $NF}')
bind=$(nm -u .obj/main.o | awk '/_Z15ConvertHIR_Bind/ {print $NF}')
drop=$(nm -u .obj/main.o | awk '/_ZN3HIR8CratePtrD1Ev$/ {print $NF}')
visit=$(nm -u .obj/hir_conv/bind.o | awk '/_ZN3HIR7Visitor11visit_crate/ {print $NF}')
sort_impl=$(nm -u .obj/main.o | awk '/ConvertHIR_ResolveUFCS_SortImpls/ {print $NF}')
[[ -n $parse && -n $hir && -n $name && -n $bind && -n $visit && -n $drop && -n $sort_impl ]] || { echo "Unexpected mrustc symbols" >&2; exit 1; }
"${CXX:-c++}" -std=c++14 -O2 -Isrc/include -Isrc -Itools/common \
  "-DDROP_SYMBOL=\"$drop\"" -Wl,--wrap="$drop" \
  "-DBIND_SYMBOL=\"$bind\"" "-DVISIT_SYMBOL=\"$visit\"" -Wl,--wrap="$bind",--wrap="$visit" \
  "-DSORT_IMPL_SYMBOL=\"$sort_impl\"" -Wl,--wrap="$sort_impl" \
  "-DPARSE_SYMBOL=\"$parse\"" "-DHIR_SYMBOL=\"$hir\"" "-DNAME_SYMBOL=\"$name\"" "$src_cpp" \
  .obj/main.o -Wl,--wrap="$parse",--wrap="$hir",--wrap="$name",--whole-archive bin/mrustc.a \
  -Wl,--no-whole-archive bin/common_lib.a -lz -s -o "$out"

[ "$want_snapshot" = 1 ] || exit 0
# The snapshot compiler: the same objects, linked statically at fixed addresses with
# its own allocator. The marker objects bound the compiler's writable globals.
main=$(nm .obj/main.o | awk '$2 == "T" && $3 == "main" {print $3}')
for sym in _Z11Expand_Initv _Z13Target_SetCfgRKNSt7__cxx1112basic_stringIcSt11char_traitsIcESaIcEEE \
           _Z12Cfg_SetValueNSt7__cxx1112basic_stringIcSt11char_traitsIcESaIcEEES4_ \
           _Z14Cfg_SetValueCbNSt7__cxx1112basic_stringIcSt11char_traitsIcESaIcEEESt8functionIFbRKS4_EE; do
  nm -u .obj/main.o | grep " $sym\$" >/dev/null || { echo "Unexpected mrustc symbols" >&2; exit 1; }
done
[ -n "$main" ] || { echo "Unexpected mrustc symbols" >&2; exit 1; }
tmp=$(mktemp -d)
trap 'rm -rf "$tmp"' EXIT
printf 'char nfcxx_snapshot_data_begin[16] = {1};\nchar nfcxx_snapshot_bss_begin[16];\n' |
  "${CC:-cc}" -x c -fno-common -c -o "$tmp/begin.o" -
printf 'char nfcxx_snapshot_data_end[16] = {1};\nchar nfcxx_snapshot_bss_end[16];\n' |
  "${CC:-cc}" -x c -fno-common -c -o "$tmp/end.o" -
# mrustc's own C allocations belong to the saved heap, those of libc do not.
for obj in .obj/main.o bin/mrustc.a bin/common_lib.a; do
  objcopy --redefine-sym malloc=nfcxx_snapshot_malloc --redefine-sym calloc=nfcxx_snapshot_calloc \
    --redefine-sym realloc=nfcxx_snapshot_realloc "$obj" "$tmp/$(basename "$obj")"
done
# GNU ld lays sections out in command line order, which the markers rely on.
if ! "${CXX:-c++}" -std=c++14 -O2 -static -no-pie -fuse-ld=bfd -Isrc/include -Isrc -Itools/common \
  "-DDROP_SYMBOL=\"$drop\"" "-DBIND_SYMBOL=\"$bind\"" "-DVISIT_SYMBOL=\"$visit\"" \
  "-DSORT_IMPL_SYMBOL=\"$sort_impl\"" "-DPARSE_SYMBOL=\"$parse\"" "-DHIR_SYMBOL=\"$hir\"" \
  "-DNAME_SYMBOL=\"$name\"" \
  -Wl,--wrap="$drop",--wrap="$bind",--wrap="$visit",--wrap="$sort_impl",--wrap="$parse",--wrap="$hir",--wrap="$name" \
  -Wl,--wrap=main,--wrap=_Z11Expand_Initv \
  -Wl,--eh-frame-hdr,--wrap=__register_frame_info,--wrap=__deregister_frame_info \
  -Wl,--wrap=_Z13Target_SetCfgRKNSt7__cxx1112basic_stringIcSt11char_traitsIcESaIcEEE \
  -Wl,--wrap=_Z12Cfg_SetValueNSt7__cxx1112basic_stringIcSt11char_traitsIcESaIcEEES4_ \
  -Wl,--wrap=_Z14Cfg_SetValueCbNSt7__cxx1112basic_stringIcSt11char_traitsIcESaIcEEESt8functionIFbRKS4_EE \
  "$tmp/begin.o" "$snapshot_cpp" "$tmp/main.o" -Wl,--whole-archive "$tmp/mrustc.a" \
  -Wl,--no-whole-archive "$tmp/common_lib.a" "$tmp/end.o" -lz -s -o "$snapshot.tmp" 2>"$tmp/link.log"; then
  # A host without static libraries keeps the ordinary compiler.
  echo "setup-mrustc-session: mrustc-snapshot not built ($(head -1 "$tmp/link.log"))" >&2
  rm -f "$snapshot.tmp" "$snapshot"
  exit 0
fi
mv "$snapshot.tmp" "$snapshot"
