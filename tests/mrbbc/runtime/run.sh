#!/usr/bin/env bash
# The runtime's own tests (tests/mrbbc/runtime): gc_test.c checks the collector of mrbrt.c under mrbbc_run. The test sets its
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
