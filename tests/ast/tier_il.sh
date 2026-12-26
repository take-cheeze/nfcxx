#!/usr/bin/env bash
# The IL route of nfcast's tier (docs/notes/ast.md, "The IL written by the tier"; NFCAST_TIER_JIT=il): the tier writes a unit's
# Path B IL from its lowered form and tools/pathb-jit compiles it in the host process, so that no process is started at all. With
# the driver of tests/ast (driver.cpp), every function and loop compiled at its first call or iteration, and with NFCXX naming a
# driver that does not exist (a unit that needed a child would fail to compile):
#   - the tier's cases (cases/tier_kernels.lua, tier_osr.lua, tier_math.lua, tier_tables.lua, tier_edges.lua) give their .out
#     files, every unit is written as IL (the driver's --stats says how many), none falls back and none fails; a second run
#     takes the machine code from pathb-jit's cache
#   - tier_osr.lua also with the tier in the background and with the JIT (which hands its loops to this tier), and
#     counts/tier.lua's kernels in a run that counts (NFCAST_TIER_COUNT=1)
#   - the way back, with the real driver: a unit the route does not take (NFCAST_TIER_IL_MAX=1 leaves the second one) goes the
#     pathb-jit way, a profile build (NFCAST_TIER_PROFILE=1) is a shared object, and without the library every unit is one
#   tests/ast/tier_il.sh [DRIVER]      DRIVER: tests/ast/driver.cpp built by nfcxx (tests/ast/run.sh passes its own, for its
#                                         Path B build); built here, on Path B, when it is not given
# Skipped (exit 0) without build/pathb-jit/libpathb-jit.so (ruby scripts/pathb-jit.rb). tests/ast/tier.cpp has the checks
# through the C++ API; NFCAST_TIER_JIT=il tests/ast/run.sh runs every case of the suite on the route.
cd "$(dirname "$0")/../.."
if [ ! -f build/pathb-jit/libpathb-jit.so ]; then
  echo "skip ast tier (IL route): no build/pathb-jit/libpathb-jit.so (ruby scripts/pathb-jit.rb)"; exit 0
fi
tmp=$(mktemp -d); trap 'rm -rf "$tmp"' EXIT
drv=${1:-}
if [ -z "$drv" ]; then
  drv=$tmp/driver
  NFCXX_BACKEND=pathb ./nfcxx -O2 -I lib/ast tests/ast/driver.cpp lib/ast/nfcast_core.cpp lib/ast/nfcast_ops.cpp lib/ast/nfcast_parse.cpp \
    lib/ast/nfcast_nodes.cpp lib/ast/nfcast_lib.cpp lib/ast/nfcast_tier.cpp lib/ast/nfcast_jit.cpp lib/ast/nfcast_jitprof.cpp \
    lib/ast/nfcast_bytecode.cpp tools/lua54bc/lua54_chunk.cpp -o "$drv" > "$tmp/build.log" 2>&1 || { echo "FAIL ast tier il (build)"; grep -v prelinker "$tmp/build.log" | head -20; exit 1; }
fi
unset NFCAST_TIER NFCAST_TIER_COUNT NFCAST_TIER_THRESHOLD NFCAST_TIER_DEBUG NFCAST_TIER_PROFILE NFCAST_TIER_DIRECT NFCAST_TIER_UPGRADE \
  NFCAST_TIER_JIT_LIB NFCAST_TIER_SHARE NFCAST_TIER_IL_MAX NFCEVAL_JIT_LIB
real="$PWD/nfcxx"
# (the library is found next to the driver, which is not there: it is named)
export NFCXX=/nonexistent/dir/nfcxx NFCAST_TIER_JIT=il NFCAST_TIER_THRESHOLD=1 NFCAST_TIER_JIT_LIB="$PWD/build/pathb-jit/libpathb-jit.so"
fail=0
# stat FILE NAME: the counter NAME= of the driver's --stats lines in FILE (the first one of that name)
stat() { sed -n -E "s/.*[ (]$2=([0-9]+).*/\1/p" "$1" | head -1; }
# run TAG CACHE LUA [NAME=VALUE...] [-- DRIVER-OPTION...]: the program with the tier on; stdout to $tmp/TAG.out, --stats to $tmp/TAG.err
run() {
  local tag=$1 cache=$2 lua=$3; shift 3
  local env=() opts=()
  while [ $# -gt 0 ] && [ "$1" != -- ]; do env+=("$1"); shift; done
  [ $# -gt 0 ] && shift
  opts=("$@")
  (cd "$(dirname "$lua")" && env NFCAST_TIER=sync "${env[@]}" NFCAST_TIER_CACHE="$cache" "$drv" --stats "${opts[@]}" "$(basename "$lua")" > "$tmp/$tag.out" 2> "$tmp/$tag.err")
}
bad() { echo "FAIL ast tier il: $1"; shift; for f in "$@"; do grep -E '^tier|^lua:|nfcast' "$f" | head -6; done; fail=1; }

# check TAG WANT: the run TAG printed WANT, and every unit it compiled was written as IL: no way back, no failure
check() {
  cmp -s "$tmp/$1.out" "$2" || { bad "$1: the output differs" "$tmp/$1.err"; diff "$2" "$tmp/$1.out" | head -5; return 1; }
  [ "$(stat "$tmp/$1.err" il_units)" -gt 0 ] && [ "$(stat "$tmp/$1.err" il_units)" = "$(stat "$tmp/$1.err" compiled)" ] &&
    [ "$(stat "$tmp/$1.err" il_fallbacks)" = 0 ] && [ "$(stat "$tmp/$1.err" failed)" = 0 ] ||
    { bad "$1: a unit was not written as IL, or a compile failed" "$tmp/$1.err"; return 1; }
}
# The tier's cases: with nothing in the cache, and again with pathb-jit's machine code in <cache>/jit (the same units, none compiled)
units=""
for name in tier_kernels tier_osr tier_math tier_tables tier_edges; do
  lua=tests/ast/cases/$name.lua; want=tests/ast/cases/$name.out
  run "$name.sync" "$tmp/c.$name" "$lua" && check "$name.sync" "$want" || continue
  units="$units $(stat "$tmp/$name.sync.err" il_units)"
  run "$name.warm" "$tmp/c.$name" "$lua" && check "$name.warm" "$want" &&
    [ "$(stat "$tmp/$name.warm.err" compiles)" = 0 ] && [ "$(stat "$tmp/$name.warm.err" cache_hits)" = "$(stat "$tmp/$name.sync.err" compiled)" ] &&
    [ "$(stat "$tmp/$name.warm.err" il_units)" = "$(stat "$tmp/$name.sync.err" il_units)" ] && ls "$tmp/c.$name"/jit/* > /dev/null 2>&1 ||
    bad "$name: the second run did not take its code from pathb-jit's cache" "$tmp/$name.sync.err" "$tmp/$name.warm.err"
done
# The loops' case in the background and with the JIT (which hands its loops to this tier)
run tier_osr.async "$tmp/c.async" tests/ast/cases/tier_osr.lua NFCAST_TIER=async && check tier_osr.async tests/ast/cases/tier_osr.out
run tier_osr.jit "$tmp/c.jit" tests/ast/cases/tier_osr.lua -- --jit && check tier_osr.jit tests/ast/cases/tier_osr.out
# A run that counts: the compiled code adds what it ran to the engine's counters (the exact counts are tests/ast/run.sh's, with
# NFCAST_TIER_JIT=il); here, that such a unit is written as IL and prints the same
(cd tests/ast/counts && NFCAST_TIER=0 "$drv" tier.lua > "$tmp/count.want") || bad "counts/tier.lua does not run"
run count "$tmp/c.count" tests/ast/counts/tier.lua NFCAST_TIER_COUNT=1 && check count "$tmp/count.want"

# The way back, with the real driver. Of two kernels the second is left to the pathb-jit route; with no library both are shared
# objects; a profile build is the gcc back end's and never IL.
two=tests/ast/profile/two.lua
(cd tests/ast/profile && NFCAST_TIER=0 "$drv" two.lua > "$tmp/two.want") || bad "two.lua does not run"
run two.il "$tmp/c.two" "$two" && check two.il "$tmp/two.want" && [ "$(stat "$tmp/two.il.err" il_units)" = 2 ] || bad "two.lua: two units of IL" "$tmp/two.il.err"
run two.max "$tmp/c.max" "$two" NFCXX="$real" NFCAST_TIER_JIT_LIB= NFCAST_TIER_IL_MAX=1 && cmp -s "$tmp/two.max.out" "$tmp/two.want" &&
  [ "$(stat "$tmp/two.max.err" il_units)" = 1 ] && [ "$(stat "$tmp/two.max.err" il_fallbacks)" = 1 ] && [ "$(stat "$tmp/two.max.err" units)" = 1 ] &&
  [ "$(stat "$tmp/two.max.err" compiled)" = 2 ] && [ "$(stat "$tmp/two.max.err" failed)" = 0 ] ||
  bad "a unit that is not written as IL must go the pathb-jit way" "$tmp/two.max.err"
run two.nolib "$tmp/c.nolib" "$two" NFCXX="$real" NFCAST_TIER_JIT_LIB=/nonexistent/libpathb-jit.so && cmp -s "$tmp/two.nolib.out" "$tmp/two.want" &&
  [ "$(stat "$tmp/two.nolib.err" il_units)" = 0 ] && [ "$(stat "$tmp/two.nolib.err" il_fallbacks)" = 2 ] && [ "$(stat "$tmp/two.nolib.err" fallbacks)" = 2 ] &&
  [ "$(stat "$tmp/two.nolib.err" compiled)" = 2 ] && [ "$(stat "$tmp/two.nolib.err" failed)" = 0 ] ||
  bad "without the library the units must be shared objects" "$tmp/two.nolib.err"
if run prof "$tmp/c.prof" tests/ast/profile/fib.lua NFCXX="$real" NFCAST_TIER_JIT_LIB= NFCAST_TIER_PROFILE=1 NFCXX_PROFILE="$tmp/fib.prof" && grep -qx 6765 "$tmp/prof.out" &&
   [ "$(stat "$tmp/prof.err" il_units)" = 0 ] && [ "$(stat "$tmp/prof.err" units)" = 0 ] && [ "$(stat "$tmp/prof.err" compiled)" = 1 ] && [ -s "$tmp/fib.prof" ]; then :
else bad "a profile build must be a shared object" "$tmp/prof.err"; fi

[ $fail = 0 ] && echo "ok   ast tier (IL route): the tier's cases are written as IL and compiled in process with no driver ($(echo $units | tr ' ' '+') units, none falls back; also in the background, with the JIT and counting), a second run takes pathb-jit's cache, and a unit left out, a missing library and a profile build go the C++ routes"
exit $fail
