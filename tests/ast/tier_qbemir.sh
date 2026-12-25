#!/usr/bin/env bash
# The qbemir route of nfcast's tier (docs/notes/ast.md, "Compiling", "In process through qbemir"; NFCAST_TIER_JIT=qbemir): the
# generated C++ becomes Path B's QBE IL in a child process and machine code in the host, through qbemir (tools/qbe-mir, MIR). With
# the driver of tests/ast (driver.cpp), every function and loop compiled at its first call or iteration:
#   - the tier's cases (cases/tier_kernels.lua, tier_osr.lua) give their .out files, units are compiled in process (the driver's
#     --stats says how many) and none fails; a second run takes the IL and the machine code from the caches: no child process
#   - tier_osr.lua also with the tier compiling in the background and with the JIT; profile/two.lua with the IL written by the whole
#     driver (NFCAST_TIER_DIRECT=0) and with the upgrade to the shared object (NFCAST_TIER_UPGRADE=1)
#   - what the route does not take goes the shared-object way and gives the same output: no qbemir library, a profile build
#     (NFCAST_TIER_PROFILE=1, which is gcc's), a unit with a function that never returns (MIR's inliner), which the next run knows
#   tests/ast/tier_qbemir.sh [DRIVER]     DRIVER: tests/ast/driver.cpp built by nfcxx (tests/ast/run.sh passes its own, for its
#                                         Path B build); built here, on Path B, when it is not given
# Skipped (exit 0) without build/qbe-mir/libqbemir.so (scripts/setup-qbe-mir.sh) or off x86-64. tests/ast/tier.cpp has the checks
# through the C++ API; NFCAST_TIER_JIT=qbemir tests/ast/run.sh runs every case of the suite on the route.
cd "$(dirname "$0")/../.."
if [ ! -f build/qbe-mir/libqbemir.so ] || [ "$(uname -m)" != x86_64 ]; then
  echo "skip ast tier (qbemir route): no build/qbe-mir/libqbemir.so (scripts/setup-qbe-mir.sh), or not x86-64"; exit 0
fi
tmp=$(mktemp -d); trap 'rm -rf "$tmp"' EXIT
drv=${1:-}
if [ -z "$drv" ]; then
  drv=$tmp/driver
  NFCXX_BACKEND=pathb ./nfcxx -O2 -I lib/ast tests/ast/driver.cpp lib/ast/nfcast_core.cpp lib/ast/nfcast_ops.cpp lib/ast/nfcast_parse.cpp \
    lib/ast/nfcast_nodes.cpp lib/ast/nfcast_lib.cpp lib/ast/nfcast_tier.cpp lib/ast/nfcast_jit.cpp lib/ast/nfcast_jitprof.cpp \
    lib/ast/nfcast_bytecode.cpp tools/lua54bc/lua54_chunk.cpp -o "$drv" > "$tmp/build.log" 2>&1 || { echo "FAIL ast tier qbemir (build)"; grep -v prelinker "$tmp/build.log" | head -20; exit 1; }
fi
unset NFCAST_TIER NFCAST_TIER_COUNT NFCAST_TIER_THRESHOLD NFCAST_TIER_DEBUG NFCAST_TIER_PROFILE NFCAST_TIER_DIRECT NFCAST_TIER_UPGRADE \
  NFCAST_TIER_QBEMIR_LIB NFCAST_TIER_QBEMIR_OPT NFCAST_TIER_SHARE NFCEVAL_QBEMIR_LIB
export NFCXX="$PWD/nfcxx" NFCAST_TIER_JIT=qbemir NFCAST_TIER_THRESHOLD=1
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
bad() { echo "FAIL ast tier qbemir: $1"; shift; for f in "$@"; do grep -E '^tier|^lua:|nfcast' "$f" | head -6; done; fail=1; }

# check TAG WANT: the run TAG printed WANT, compiled units in process and failed none
check() {
  cmp -s "$tmp/$1.out" "$2" || { bad "$1: the output differs" "$tmp/$1.err"; diff "$2" "$tmp/$1.out" | head -5; return 1; }
  [ "$(stat "$tmp/$1.err" units)" -gt 0 ] && [ "$(stat "$tmp/$1.err" failed)" = 0 ] || { bad "$1: no unit was compiled in process, or a compile failed" "$tmp/$1.err"; return 1; }
}
# The tier's two cases (some two hundred units): waiting for the code, and again from the caches (the IL next to the tier's entries,
# the machine code in <cache>/qbemir): no child process, the same units.
for name in tier_kernels tier_osr; do
  lua=tests/ast/cases/$name.lua; want=tests/ast/cases/$name.out
  run "$name.sync" "$tmp/c.$name" "$lua" && check "$name.sync" "$want" || continue
  run "$name.warm" "$tmp/c.$name" "$lua" && cmp -s "$tmp/$name.warm.out" "$want" &&
    [ "$(stat "$tmp/$name.warm.err" compiles)" = 0 ] && [ "$(stat "$tmp/$name.warm.err" cache_hits)" = "$(stat "$tmp/$name.sync.err" compiled)" ] &&
    [ "$(stat "$tmp/$name.warm.err" units)" = "$(stat "$tmp/$name.sync.err" units)" ] && ls "$tmp/c.$name"/qbemir/* > /dev/null 2>&1 ||
    bad "$name: the second run did not take its code from the caches" "$tmp/$name.sync.err" "$tmp/$name.warm.err"
done
# The loops' case in the background and with the JIT (which hands its loops to this tier)
run tier_osr.async "$tmp/c.async" tests/ast/cases/tier_osr.lua NFCAST_TIER=async && check tier_osr.async tests/ast/cases/tier_osr.out
run tier_osr.jit "$tmp/c.jit" tests/ast/cases/tier_osr.lua -- --jit && check tier_osr.jit tests/ast/cases/tier_osr.out
# A program of two kernels: the IL written by the whole driver; the upgrade; and no qbemir, where both units are shared objects
two=tests/ast/profile/two.lua
(cd tests/ast/profile && NFCAST_TIER=0 "$drv" two.lua > "$tmp/two.want") || bad "two.lua does not run"
run two.driver "$tmp/c.driver" "$two" NFCAST_TIER_DIRECT=0 && check two.driver "$tmp/two.want" && [ "$(stat "$tmp/two.driver.err" fallbacks)" = 0 ] || bad "two.lua, the IL from the driver" "$tmp/two.driver.err"
run two.upgrade "$tmp/c.upgrade" "$two" NFCAST_TIER_UPGRADE=1 && check two.upgrade "$tmp/two.want" || bad "two.lua with the upgrade" "$tmp/two.upgrade.err"
run two.nolib "$tmp/c.nolib" "$two" NFCAST_TIER_QBEMIR_LIB=/nonexistent/libqbemir.so && cmp -s "$tmp/two.nolib.out" "$tmp/two.want" &&
  [ "$(stat "$tmp/two.nolib.err" units)" = 0 ] && [ "$(stat "$tmp/two.nolib.err" fallbacks)" = 2 ] && [ "$(stat "$tmp/two.nolib.err" failed)" = 0 ] ||
  bad "without the library the units must be shared objects" "$tmp/two.nolib.err"

# A profile build is the gcc back end's and links the profiler runtime: the shared-object route, and the profile is written.
if run prof "$tmp/c.prof" tests/ast/profile/fib.lua NFCAST_TIER_PROFILE=1 NFCXX_PROFILE="$tmp/fib.prof" && grep -qx 6765 "$tmp/prof.out" &&
   [ "$(stat "$tmp/prof.err" units)" = 0 ] && [ "$(stat "$tmp/prof.err" compiled)" = 1 ] && [ -s "$tmp/fib.prof" ]; then :
else bad "a profile build must be a shared object" "$tmp/prof.err"; fi

# A function that never returns: the unit is refused before MIR sees it, the driver builds a shared object, and a .noil file in the
# cache sends the next run to it at once.
cat > "$tmp/spin.lua" <<'EOF'
local function spin(n) while true do n = n + 1 end return n end
local function add(x, y) return x + y end
function g(a) return add(1 // a, spin(0)) end
print(pcall(g, 0))
EOF
if run spin "$tmp/c.spin" "$tmp/spin.lua" && grep -q "attempt to divide by zero" "$tmp/spin.out" && [ "$(stat "$tmp/spin.err" units)" = 0 ] &&
   [ "$(stat "$tmp/spin.err" fallbacks)" = 1 ] && ls "$tmp/c.spin"/*.noil > /dev/null 2>&1 &&
   run spin2 "$tmp/c.spin" "$tmp/spin.lua" && grep -q "attempt to divide by zero" "$tmp/spin2.out" && [ "$(stat "$tmp/spin2.err" compiles)" = 0 ] &&
   [ "$(stat "$tmp/spin2.err" cache_hits)" = 1 ]; then :
else bad "a unit with a function that never returns must be a shared object, known to the next run" "$tmp/spin.err" "$tmp/spin2.err"; fi

[ $fail = 0 ] && echo "ok   ast tier (qbemir route): the tier's cases compile in process ($(stat "$tmp/tier_kernels.sync.err" units) and $(stat "$tmp/tier_osr.sync.err" units) units; also in the background, with the JIT, through the driver, with the upgrade), a second run starts no child, and a missing library, a profile build and a unit MIR's inliner does not take are shared objects"
exit $fail
