#!/usr/bin/env bash
# The Lua runtime on MMTk (-DLUA54RT_GC_MMTK=1, tools/mmtk-mrbbc; docs/notes/lua54-mmtk.md): the collector test
# (gc_test.c: weak values, ephemerons, finalizers, the conservative scan of the C stack) with the runtime's own collector
# and on MMTk, each at the default threshold and at LUA54RT_GC_THRESHOLD=1, then on MMTk's MarkSweep and with one GC
# thread; then, when LUA names a Lua 5.4.9 interpreter, the lowered programs (tests/lua54bc/lower/run.sh) linked with the
# binding. MRBBC_MMTK_LIB names the binding's archive; by default tools/mmtk-mrbbc/build.sh builds it with cargo.
#   [LUA=/path/to/lua] tests/lua54bc/mmtk/run.sh
set -u
root=$(cd "$(dirname "$0")/../../.." && pwd)
lib=${MRBBC_MMTK_LIB:-}
if [ -z "$lib" ]; then
  lib=$("$root/tools/mmtk-mrbbc/build.sh" "${MRBBC_MMTK_BUILD:-cargo}") || { echo "FAIL: building tools/mmtk-mrbbc"; exit 1; }
fi
libs="$lib -lpthread -ldl -lm -latomic"
work=${TMPDIR:-/tmp}/lua54bc-mmtk.$$
mkdir -p "$work"
trap 'rm -rf "$work"' EXIT
flags="-std=gnu11 -Wall -Wextra -Werror -O2"

fail=0
cc $flags -o "$work/gc_own" "$root/tests/lua54bc/mmtk/gc_test.c" -lm || exit 1
# shellcheck disable=SC2086
cc $flags -DLUA54RT_GC_MMTK=1 -o "$work/gc_mmtk" "$root/tests/lua54bc/mmtk/gc_test.c" $libs || exit 1
run() {   # run LABEL BINARY [VAR=VALUE...]
  local label=$1 bin=$2
  shift 2
  if got=$(env "$@" "$bin" 2>&1) && printf '%s\n' "$got" | grep -qx 'gc_test: ok'; then
    echo "gc_test ($label): ok"
  else
    echo "FAIL gc_test ($label):"
    printf '%s\n' "$got" | grep -v ': ok$' | head -20
    fail=1
  fi
}
for th in "" 1; do
  run "own collector, threshold ${th:-default}" "$work/gc_own" LUA54RT_GC_THRESHOLD=$th
  run "MMTk Immix, threshold ${th:-default}" "$work/gc_mmtk" LUA54RT_GC_THRESHOLD=$th
done
run "MMTk MarkSweep" "$work/gc_mmtk" MMTK_PLAN=MarkSweep
run "MMTk, one GC thread" "$work/gc_mmtk" MMTK_THREADS=1

if [ -n "${LUA:-}" ]; then
  RT_CFLAGS="-DLUA54RT_GC_MMTK=1" RT_LIBS="$libs" "$root/tests/lua54bc/lower/run.sh"
  st=$?
  [ "$st" -ne 0 ] && [ "$st" -ne 77 ] && fail=1
else
  echo "lua54bc-mmtk: the lowered programs skipped (set LUA to a Lua 5.4.9 interpreter)"
fi
exit $fail
