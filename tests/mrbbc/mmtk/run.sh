#!/usr/bin/env bash
# The mrbbc runtime on MMTk (-DMRBBC_GC_MMTK=1, tools/mmtk-mrbbc; docs/notes/mrbbc-mmtk.md): the runtime's collector tests
# (gc_test.c, fiber_test.c with its three stack kinds) at the default threshold and at MRBBC_GC_THRESHOLD=1, then the lowered
# programs (tests/mrbbc/lower/run.sh) linked with the binding. MRBBC_MMTK_LIB names the binding's archive; by default
# tools/mmtk-mrbbc/build.sh builds it with cargo (MRBBC_MMTK_BUILD=mrustc: with mrustc, through the monomir route).
# MRBBC_GC_THRESHOLD and the other settings of tests/mrbbc/lower/run.sh pass through; MMTK_* options reach MMTk
# (MMTK_PLAN, MMTK_THREADS, MMTK_GC_TRIGGER).
# The runtime tests also run with the conservative scan of the C stack (MRBBC_MMTK_CONSERVATIVE_LIB, below).
#   tests/mrbbc/mmtk/run.sh [--runtime-only]
set -u
root=$(cd "$(dirname "$0")/../../.." && pwd)
rt=$root/tests/mrbbc/runtime
lib=${MRBBC_MMTK_LIB:-}
if [ -z "$lib" ]; then
  lib=$("$root/tools/mmtk-mrbbc/build.sh" "${MRBBC_MMTK_BUILD:-cargo}") || { echo "FAIL: building tools/mmtk-mrbbc"; exit 1; }
fi
# -latomic: mrustc's core calls __atomic_compare_exchange_16 for 128-bit atomics
libs="$lib -lpthread -ldl -lm -latomic"
work=${TMPDIR:-/tmp}/mrbbc-mmtk.$$
mkdir -p "$work"
trap 'rm -rf "$work"' EXIT
onig_out=$("$rt/naraku.sh") || exit 1
onig_inc=$(printf '%s\n' "$onig_out" | sed -n 1p)
onig_lib=$(printf '%s\n' "$onig_out" | sed -n 2p)
flags="-std=c99 -Wall -Wextra -Werror -O2 -DMRBBC_VALUE=${MRBBC_VALUE:-8} -DMRBBC_GC_MMTK=1 -I$onig_inc"

fail=0
# shellcheck disable=SC2086
cc $flags -o "$work/gc_test" "$rt/gc_test.c" "$rt/mrbrt.c" "$onig_lib" $libs || exit 1
for th in "" 1; do
  if got=$(MRBBC_GC_STATS=1 MRBBC_GC_THRESHOLD=$th "$work/gc_test" 2>&1); then
    echo "gc_test (threshold ${th:-default}): $(echo $got)"
  else
    echo "FAIL gc_test (threshold ${th:-default}): $got"
    fail=1
  fi
done
for cfg in "" -DMRBBC_FIBER_GUARD_PAGE=1 -DMRBBC_FIBER_UCONTEXT=1; do
  # shellcheck disable=SC2086
  cc $flags $cfg -o "$work/fiber_test" "$rt/fiber_test.c" "$rt/mrbrt.c" "$onig_lib" $libs || { fail=1; continue; }
  for th in "" 1; do
    if got=$(MRBBC_GC_STATS=1 MRBBC_GC_THRESHOLD=$th "$work/fiber_test" 2>&1); then
      echo "fiber_test (${cfg:-heap stacks}, threshold ${th:-default}): $(echo $got)"
    else
      echo "FAIL fiber_test (${cfg:-heap stacks}, threshold ${th:-default}): $got"
      fail=1
    fi
  done
done
# the C stack scanned word by word (-DMRBBC_GC_CONSERVATIVE=1, what C extensions need), with the binding that keeps the valid-object bits;
# MRBBC_MMTK_CONSERVATIVE_LIB names its archive
clib=${MRBBC_MMTK_CONSERVATIVE_LIB:-}
if [ -z "$clib" ] && [ -z "${MRBBC_MMTK_LIB:-}" ] && [ "${MRBBC_MMTK_BUILD:-cargo}" = cargo ]; then
  clib=$("$root/tools/mmtk-mrbbc/build.sh" conservative) || { echo "FAIL: building tools/mmtk-mrbbc (conservative)"; fail=1; }
fi
if [ -n "$clib" ]; then
  for prog in gc_test fiber_test; do
    # shellcheck disable=SC2086
    cc $flags -DMRBBC_GC_CONSERVATIVE=1 -o "$work/$prog" "$rt/$prog.c" "$rt/mrbrt.c" "$onig_lib" "$clib" -lpthread -ldl -lm -latomic || { fail=1; continue; }
    for th in "" 1; do
      if got=$(MRBBC_GC_STATS=1 MRBBC_GC_THRESHOLD=$th "$work/$prog" 2>&1); then
        echo "$prog (conservative, threshold ${th:-default}): $(echo $got)"
      else
        echo "FAIL $prog (conservative, threshold ${th:-default}): $got"
        fail=1
      fi
    done
  done
fi
[ "${1:-}" = --runtime-only ] && exit $fail

RT_CFLAGS="${RT_CFLAGS:-} -DMRBBC_GC_MMTK=1" RT_LIBS="$libs" "$root/tests/mrbbc/lower/run.sh" || fail=1
exit $fail
