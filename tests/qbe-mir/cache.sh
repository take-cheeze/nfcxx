#!/usr/bin/env bash
# qbemir's code cache (qbemir-run --cache DIR; docs/notes/qbe-mir.md): each of QBE's tests (3rd/qbe/test/*.ssa, with
# its C driver; and tests/qbe-mir/il/*.ssa) runs once to fill an empty cache and again from it. The second run must take every function from the
# cache (none compiled), and print and return what the first did; then the cache files are corrupted and the run must
# still give the same (a file that does not read is not used).
#   tests/qbe-mir/cache.sh [TEST.ssa...]      build first: scripts/setup-qbe-mir.sh
#   QBE_MIR_FLAGS="-O0 --eager" tests/qbe-mir/cache.sh   other qbemir-run options
#   QBEMIR_ARCH=aarch64 tests/qbe-mir/cache.sh            another target's build, under qemu (tests/qbe-mir/arch.sh)
set -uo pipefail
root=$(cd "$(dirname "$0")/../.." && pwd)
. "$root/tests/qbe-mir/arch.sh"
run=$qmdir/qbemir-run
[ -x "$run" ] || { echo "qbe-mir cache: ${qmdir#$root/}/qbemir-run is not built (scripts/setup-qbe-mir.sh)" >&2; exit 2; }
tmp=$(mktemp -d)
trap 'rm -rf "$tmp"' EXIT

extract() {
  awk "/^# >>> $1/ { p = 1; next } /^# <<</ { p = 0 } p" "$2" | sed -e 's/# //' -e 's/#$//'
}

exp=$root/tests/qbe-mir/expected
[ -f "$exp-$qmarch" ] && exp=$exp-$qmarch
skip=$(awk '!/^#/ {print $1}' "$exp")   # refused, or a driver c2mir gets wrong
if [ $# -gt 0 ]; then tests=("$@"); else tests=("$root"/3rd/qbe/test/[!_]*.ssa "$root"/tests/qbe-mir/il/*.ssa); fi
pass=0 fail=0 loaded=0
for t in "${tests[@]}"; do
  n=$(basename "$t")
  if sed -e 1q "$t" | grep -q "skip.* $qmqbe\( .*\)\?$"; then continue; fi
  grep -qx "$n" <<<"$skip" && continue
  extract driver "$t" > "$tmp/drv.c"
  args=()
  [ -s "$tmp/drv.c" ] && args=(--driver "$tmp/drv.c")
  rm -rf "$tmp/c"; mkdir "$tmp/c"
  # shellcheck disable=SC2086
  go() { "${qmemu[@]}" "$run" ${QBE_MIR_FLAGS:-} --time --cache "$tmp/c" "$t" "${args[@]}" -- a b c > "$tmp/out$1" 2> "$tmp/err$1"
         echo "$?" >> "$tmp/out$1"; }
  go 1; go 2
  for f in "$tmp"/c/*.qmc; do [ -f "$f" ] && printf 'garbage' | dd of="$f" bs=1 seek=$(( $(stat -c %s "$f") / 2 )) conv=notrunc 2>/dev/null; done
  go 3
  stat=$(grep -o '[0-9]* functions from the cache, [0-9]* compiled' "$tmp/err2")
  if ! cmp -s "$tmp/out1" "$tmp/out2" || ! cmp -s "$tmp/out1" "$tmp/out3"; then
    fail=$((fail+1)); echo "FAIL $n: the runs differ"; diff "$tmp/out1" "$tmp/out2" | head -5; diff "$tmp/out1" "$tmp/out3" | head -5
  elif ! grep -q '^[1-9][0-9]* functions from the cache, 0 compiled$' <<<"$stat" &&
       ! { [ "$stat" = "0 functions from the cache, 0 compiled" ] && grep -q '^qbemir-run: sljit compiled [0-9]* functions (MIR 0)' "$tmp/err2"; }; then
    # (with --sljit, a unit whose functions are all sljit's has nothing in the cache)
    fail=$((fail+1)); echo "FAIL $n: the second run: ${stat:-no cache statistics}"; head -3 "$tmp/err2"
  else
    pass=$((pass+1)); loaded=$((loaded+${stat%% *}))
  fi
done
echo "qbe-mir cache: $pass passed ($loaded functions from the cache), $fail failed"
[ "$fail" -eq 0 ]
