#!/usr/bin/env bash
# Put be/nfcxx_c99_complex.c (complex arithmetic with gcc's results) into the libC.a of the EDG build in the current
# directory: the functions it defines replace those of the same names in lib_src/c99_complex.c, which eccp compiles again
# with them renamed. Run after `ninja lib/libC.a` (scripts/setup-edg.sh).
set -euo pipefail
root=$(cd "$(dirname "$0")/.." && pwd)
dir=lib_src/edg-cpp-rt-cache
cc=${1:-${NFCXX_CC:-gcc}}
"$cc" -O2 -fPIC -ffp-contract=off -c "$root/be/nfcxx_c99_complex.c" -o "$dir/nfcxx_complex.o"
# -D__c99_x=__edg_c99_x for each __c99_ function defined here (Mach-O names have one more leading underscore)
rename=$(nm -g --defined-only "$dir/nfcxx_complex.o" | sed -n 's/.* _\{0,1\}\(__c99_[A-Za-z0-9_]*\)$/-D\1=__edg\1/p' | tr '\n' ' ')
[ -n "$rename" ] || { echo "edg-complex: nfcxx_complex.o defines no __c99_ function" >&2; exit 1; }
commands=$(ninja -t commands lib/libC.a)
compile=$(printf '%s\n' "$commands" | grep -F 'lib_src/c99_complex.c' | tail -n 1)
archive=$(printf '%s\n' "$commands" | tail -n 1)
(eval "${compile/ -o / $rename-o }") # the command starts with a cd
eval "${archive//$dir\/c99_complex.o/$dir/c99_complex.o $dir/nfcxx_complex.o}"
