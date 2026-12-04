#!/usr/bin/env bash
# The runtime's own tests (tests/mrbbc/runtime): gc_test.c checks the collector of mrbrt.c under mrbbc_run, fiber_test.c its
# fibers. The test sets its
# own thresholds, so the two runs here differ only before its body starts; MRBBC_GC_THRESHOLD=1 over the whole programs is
# what tests/mrbbc/lower/run.sh exercises.
#
#   tests/mrbbc/runtime/run.sh
set -u
root=$(cd "$(dirname "$0")/../../.." && pwd)
rt=$root/tests/mrbbc/runtime
work=${TMPDIR:-/tmp}/mrbbc-runtime.$$
mkdir -p "$work"
trap 'rm -rf "$work"' EXIT

# Onigmo (the Regexp of mrbrt.c), built as a static library by onigmo.sh: its include directory and the archive
onig_out=$("$rt/onigmo.sh") || exit 1
onig_inc=$(printf '%s\n' "$onig_out" | sed -n 1p)
onig_lib=$(printf '%s\n' "$onig_out" | sed -n 2p)
cc -std=c99 -Wall -Wextra -Werror -DMRBBC_VALUE="${MRBBC_VALUE:-8}" -I"$onig_inc" -c -o "$work/mrbrt.o" "$rt/mrbrt.c" || exit 1
cc -std=c99 -Wall -Wextra -Werror -DMRBBC_VALUE="${MRBBC_VALUE:-8}" -o "$work/gc_test" "$rt/gc_test.c" "$work/mrbrt.o" "$onig_lib" -lm || exit 1

fail=0
for th in "" 1; do
  label=${th:-default}
  if ! got=$(MRBBC_GC_THRESHOLD=$th "$work/gc_test" 2>&1); then
    echo "FAIL gc_test (threshold $label): $got"
    fail=1
    continue
  fi
  echo "gc_test (threshold $label): $got"
done

# The fibers (fiber_test.c): heap stacks (the default), mmap with a guard page, and swapcontext; a fiber that overflows its
# stack must abort with "fiber stack overflow". 32-bit Arm (the Thumb-2 switch) is fiber_arm.sh's, under qemu-arm.
for cfg in "" -DMRBBC_FIBER_GUARD_PAGE=1 -DMRBBC_FIBER_UCONTEXT=1; do
  label=${cfg:-heap stacks}
  # shellcheck disable=SC2086
  if ! cc -std=c99 -Wall -Wextra -Werror -O2 -DMRBBC_VALUE="${MRBBC_VALUE:-8}" $cfg -I"$onig_inc" -o "$work/fiber_test" \
       "$rt/fiber_test.c" "$rt/mrbrt.c" "$onig_lib" -lm; then
    echo "FAIL fiber_test ($label): the build failed"
    fail=1
    continue
  fi
  for th in "" 1; do
    if ! got=$(MRBBC_GC_THRESHOLD=$th "$work/fiber_test" 2>&1); then
      echo "FAIL fiber_test ($label, threshold ${th:-default}): $got"
      fail=1
    fi
  done
done
cc -std=c99 -Wall -Wextra -Werror -O2 -DMRBBC_VALUE="${MRBBC_VALUE:-8}" -DMRBBC_FIBER_STACK=16384 \
  -DMRBBC_FIBER_TEST_STACK=16384 -I"$onig_inc" -o "$work/fiber_overflow" "$rt/fiber_test.c" "$rt/mrbrt.c" "$onig_lib" -lm ||
  fail=1
case "$("$work/fiber_overflow" overflow 2>&1)" in
  *"fiber stack overflow"*) echo "fiber_test: ok (heap stacks, guard page, ucontext; the overflow is found)" ;;
  *) echo "FAIL fiber_test overflow: the overflow was not reported"; fail=1 ;;
esac

# The native mrbgem methods (mruby_compat): the C++ test in this value layout, and under forced collection
for stress in "" 1; do
  if ! MRBBC_VALUE="${MRBBC_VALUE:-8}" NATIVE_GC_STRESS=$stress "$rt/mruby_compat/test/run_native_gem.sh" > "$work/native.txt" 2>&1; then
    echo "FAIL native gem test (value ${MRBBC_VALUE:-8}, GC stress ${stress:-off}):"
    cat "$work/native.txt"
    fail=1
  else
    echo "native gem test (value ${MRBBC_VALUE:-8}, GC stress ${stress:-off}): $(tail -1 "$work/native.txt")"
  fi
done

if [ "$fail" -ne 0 ]; then
  echo "mrbbc-runtime: FAILED"
  exit 1
fi
echo "mrbbc-runtime: gc_test passes with the automatic threshold and with MRBBC_GC_THRESHOLD=1"
