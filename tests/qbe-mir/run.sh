#!/usr/bin/env bash
# qbemir (docs/notes/qbe-mir.md) on QBE's own tests (3rd/qbe/test/*.ssa) and qbemir's own in the same form
# (tests/qbe-mir/il/*.ssa): each test's IL and its C driver are
# compiled in one process (the IL by qbemir, the driver by MIR's c2mir), run with the arguments a b c, and checked
# as QBE's tools/test.sh checks them (the expected output, or exit status 0). tests/qbe-mir/expected lists the tests
# the translator refuses on purpose (a refusal elsewhere is a failure) and those whose c2mir-built driver is wrong,
# which run instead with a gcc-built host (tests/qbe-mir/NAME-host.c).
#   tests/qbe-mir/run.sh [TEST.ssa...]      build first: scripts/setup-qbe-mir.sh
#   QBE_MIR_FLAGS="-O0 --eager" tests/qbe-mir/run.sh   other qbemir-run options (MIR's level, all compiled at link)
#   QBEMIR_ARCH=aarch64 tests/qbe-mir/run.sh            another target's build, under qemu (tests/qbe-mir/arch.sh);
#                                                       tests/qbe-mir/expected-ARCH lists its own refusals and drivers
set -uo pipefail
root=$(cd "$(dirname "$0")/../.." && pwd)
. "$root/tests/qbe-mir/arch.sh"
run=$qmdir/qbemir-run
[ -x "$run" ] || { echo "qbe-mir: ${qmdir#$root/}/qbemir-run is not built (scripts/setup-qbe-mir.sh)" >&2; exit 2; }
tmp=$(mktemp -d)
trap 'rm -rf "$tmp"' EXIT

extract() {   # QBE's tools/test.sh extract: the "# >>> WHAT" section without its "# " prefixes
  awk "/^# >>> $1/ { p = 1; next } /^# <<</ { p = 0 } p" "$2" | sed -e 's/# //' -e 's/#$//'
}

exp=$root/tests/qbe-mir/expected
[ -f "$exp-$qmarch" ] && exp=$exp-$qmarch
refused=$(awk '!/^#/ && $2 == "refused" {print $1}' "$exp")
driver=$(awk '!/^#/ && $2 == "driver" {print $1}' "$exp")
if [ $# -gt 0 ]; then tests=("$@"); else tests=("$root"/3rd/qbe/test/[!_]*.ssa "$root"/tests/qbe-mir/il/*.ssa); fi
pass=0 fail=0 ref=0
for t in "${tests[@]}"; do
  n=$(basename "$t")
  if sed -e 1q "$t" | grep -q "skip.* $qmqbe\( .*\)\?$"; then continue; fi
  if grep -qx "$n" <<<"$driver"; then
    host=$root/tests/qbe-mir/${n%.ssa}-host.c
    if ${CC:-cc} -O1 -w -I"$root/tools/qbe-mir" -o "$tmp/host" "$host" "$qmdir/libqbemir.a" \
         -ldl -lm -lpthread -rdynamic 2> "$tmp/err" && "${qmemu[@]}" "$tmp/host" "$t" 2>> "$tmp/err"; then
      pass=$((pass+1))
    else
      fail=$((fail+1)); echo "FAIL $n (gcc-built host)"; head -5 "$tmp/err"
    fi
    continue
  fi
  extract driver "$t" > "$tmp/drv.c"
  extract output "$t" > "$tmp/out"
  args=()
  [ -s "$tmp/drv.c" ] && args=(--driver "$tmp/drv.c")
  timeout 60 "${qmemu[@]}" "$run" ${QBE_MIR_FLAGS:-} "${args[@]}" "$t" -- a b c > "$tmp/got" 2> "$tmp/err"
  rc=$?
  if [ $rc -eq 3 ] && grep -qx "$n" <<<"$refused"; then
    ref=$((ref+1)); continue
  fi
  if [ -s "$tmp/out" ]; then
    tr -d '\r' < "$tmp/got" | diff -u - "$tmp/out" > "$tmp/diff"; ok=$?
  else
    ok=$rc
  fi
  if [ $ok -eq 0 ] && [ $rc -ne 3 ]; then
    pass=$((pass+1))
  else
    fail=$((fail+1))
    echo "FAIL $n (status $rc)"; head -5 "$tmp/err"; [ -s "$tmp/out" ] && head -10 "$tmp/diff"
  fi
done
echo "qbe-mir: $pass passed, $fail failed, $ref refused as expected"
[ $fail -eq 0 ]
