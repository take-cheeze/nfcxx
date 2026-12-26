#!/usr/bin/env bash
# tools/pathb-jit (docs/notes/pathb-jit.md) on the tests of the IL (tests/il) and on its own (tests/pathb-jit/il): each is compiled in process
# and run with the arguments a b c. Its C driver is compiled by $CC to assembly, which goes in as a unit's `# pathb-text`. The output is what the
# test says, or the exit status is 0. Each runs ten times: with one thread, with a slot for each exported function (pathb_jit_slots), with the profile's
# counts (pathb_jit_profile: one runs out at every third entry), with each function compiled again at its second entry and what it calls inlined
# (pathb_jit_tier), with that and each frame leaving its code in the second round of a loop (pathb_jit_osr), with the frames leaving alone, with
# all of that by itself (pathb_jit_auto) and that in a thread of its own, with a cache that is empty, and with what is then in the cache.
#   tests/pathb-jit/run.sh [TEST.ssa...]
#   PATHB_JIT_ARCH=riscv64 tests/pathb-jit/run.sh   for another machine, with qemu (tests/pathb-jit/arch.sh)
set -uo pipefail
root=$(cd "$(dirname "$0")/../.." && pwd)
. "$root/tests/pathb-jit/arch.sh"
if [ $# -gt 0 ]; then tests=("$@"); else tests=("$root"/tests/il/[!_]*.ssa "$root"/tests/pathb-jit/il/*.ssa); fi

extract() {   # the "# >>> WHAT" section without its "# " prefixes
  awk "/^# >>> $1/ { p = 1; next } /^# <<</ { p = 0 } p" "$2" | sed -e 's/# //' -e 's/#$//'
}
one() {
  local t=$1 n d run how rc cmd
  n=$(basename "$t" .ssa) d=$tmp/$n
  sed -e 1q "$t" | grep -q "skip.* $jitqbe\( .*\)\?$" && return
  mkdir -p "$d/cache"
  extract driver "$t" > "$d/drv.c"
  extract output "$t" > "$d/out"
  cmd=("$t")
  if [ -s "$d/drv.c" ]; then
    $CC -O1 -w -fPIC -S -o "$d/drv.s" "$d/drv.c" 2> "$d/err" || { echo "FAIL $n: the driver"; head -5 "$d/err"; return; }
    echo "# pathb-text $(b64 < "$d/drv.s")" > "$d/drv.ssa"
    cmd+=("$d/drv.ssa")
  fi
  for how in "--threads 1" "--slots" "--slots --profile 3" "--slots --profile 2 --tier 40" "--slots --profile 2 --tier 40 --osr 40" "--profile 3 --osr 0" "--auto --profile 3" "--auto-thread --profile 3" "--cache $d/cache --time" "--cache $d/cache --time"; do
    # shellcheck disable=SC2086
    timeout 60 ${jitexec[@]+"${jitexec[@]}"} "$jit/pathb-jit" ${jitlib[@]+"${jitlib[@]}"} $how "${cmd[@]}" -- a b c > "$d/got" 2> "$d/err"
    rc=$?
    # (a test with an output may end with any status, but not by a signal, by the time limit or uncompiled)
    if [ -s "$d/out" ] && [ $rc -lt 124 ] && [ $rc != 3 ]; then diff <(tr -d '\r' < "$d/got") "$d/out" > "$d/diff"; rc=$?; fi
    [ $rc = 0 ] || { echo "FAIL $n ($how): $rc $(head -3 "$d/err")"; head -5 "$d/diff" 2> /dev/null; return; }
  done
  # (a test that ends with _exit does not say)
  if [ -s "$d/err" ] && ! grep -q 'functions from the cache' "$d/err"; then echo "FAIL $n: not from the cache: $(cat "$d/err")"; else echo "ok $n"; fi
}
export -f one extract
export tmp jit jitqbe exec="${jitexec[*]-}" libs="${jitlib[*]-}"
printf '%s\0' "${tests[@]}" | xargs -0 -P "$(nproc)" -I{} bash -c 'read -r -a jitexec <<< "$exec"; read -r -a jitlib <<< "$libs"; one "$1"' _ {} > "$tmp/log"
grep -v '^ok ' "$tmp/log"
echo "pathb-jit: $(grep -c '^ok ' "$tmp/log") passed, $(grep -c '^FAIL ' "$tmp/log") failed"
! grep -q '^FAIL ' "$tmp/log"
