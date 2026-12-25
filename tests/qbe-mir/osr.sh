#!/usr/bin/env bash
# qbemir's on-stack replacement from the sljit tier into MIR's code (QBEMIR_OSR=1), and the continuation functions it
# is made of (tools/qbe-mir/qbecont.c; docs/notes/qbe-mir.md, "On-stack replacement"):
#   - sljit/osr-host.cpp at counts 1, 7, 100 and 1000: each function of sljit/osr.ssa called once gives MIR's result
#     (every result class, parameters beyond sljit's own, a stack slot, dynamic allocs and their freeing, IL that is
#     not SSA, a jump table, landing pads that catch in the loop, an exception that leaves through both frames with
#     its cleanup run once), 12 continuations are made and entered and 2 refused (a variadic function and one with an
#     aggregate result do not ask); four threads in one loop at once; the mid-function exit of sljit/cont.ssa (a
#     specialized function whose guard fails part-way gives the generic result); a refused continuation directive;
#   - the same without QBEMIR_OSR (no continuation is made), with QBEMIR_OSR=2 (the function made at once too) and
#     with tiering in the background (QBEMIR_TIERBG=1);
#   - QBE's tests (tests/qbe-mir/run.sh) with --sljit at QBEMIR_TIERUP=1 and 2;
#   - the kernels of sljit/kernels.ssa, each called once, against -O2's results (a continuation was made);
#   - exceptions through sljit's frames (sljit/eh-host.cpp) and sljit/tier-host.cpp's threads and landing pads;
#   - random IL (sljit/fuzz.rb; QBEMIR_FUZZ programs, 20 by default) at counts 1, 3 and 40;
#   - the code cache with the sljit tier's code that asks for continuations (tests/qbe-mir/cache.sh).
#   tests/qbe-mir/osr.sh [--bench]     build first: scripts/setup-qbe-mir.sh
# --bench also prints the measurements of the note: each kernel called once with sljit alone (QBEMIR_TIERUP=0),
# tiered, tiered with on-stack replacement and MIR -O2 alone: the call's time (the best of 7), and with valgrind the process's
# instruction count (the times vary with the machine's load; the counts do not).
set -uo pipefail
root=$(cd "$(dirname "$0")/../.." && pwd)
. "$root/tests/qbe-mir/arch.sh"
lib=$qmdir/libqbemir.a
[ -f "$lib" ] || { echo "qbe-mir osr: ${lib#$root/} is not built (scripts/setup-qbe-mir.sh)" >&2; exit 2; }
x=("${qmexec[@]}")   # runs the programs built here
tmp=$(mktemp -d)
trap 'rm -rf "$tmp"' EXIT
d=$root/tests/qbe-mir/sljit
fail=0

${CXX:-g++} -O2 -I "$root/tools/qbe-mir" "$d/osr-host.cpp" "$lib" -rdynamic -ldl -lm -lpthread -o "$tmp/osr-host" || exit 1
# (the counts of continuations are x86-64's: elsewhere the sljit tier takes fewer of the functions)
want="osr: 12 made, 2 refused, entered 12"
[ "$qmarch" = x86_64 ] || want="osr: "
for c in "1 1" "7 1" "100 1" "1000 1" "100 2" "100 0" "100 -"; do
  t=${c% *} o=${c#* }
  env=(QBEMIR_TIERUP="$t")
  [ "$o" = - ] || env+=(QBEMIR_OSR="$o")
  out=$(env -u QBEMIR_OSR "${env[@]}" "${x[@]}" "$tmp/osr-host" "$d/osr.ssa" "$d/cont.ssa" 2>&1)
  rc=$?
  last=$(tail -1 <<<"$out")
  w=$want
  [ "$o" = 1 ] || [ "$o" = 2 ] || w="osr: 0 made, 0 refused, entered 0"
  [ "$o" = 2 ] && w="osr: "   # (how many get there before the function's own code takes over varies)
  if [ $rc -eq 0 ] && [[ "$last" == "$w"* ]]; then echo "osr-host at $t, QBEMIR_OSR=$o: ok: $last"
  else echo "osr-host at $t, QBEMIR_OSR=$o: FAIL: $out"; fail=1; fi
done
for t in 1 7; do
  out=$(QBEMIR_TIERBG=1 QBEMIR_TIERUP=$t QBEMIR_OSR=1 "${x[@]}" "$tmp/osr-host" "$d/osr.ssa" "$d/cont.ssa" 2>&1)
  if [ $? -eq 0 ]; then echo "osr-host in the background at $t: ok: $(tail -1 <<<"$out")"
  else echo "osr-host in the background at $t: FAIL: $out"; fail=1; fi
done

# dark.ssa at 1: as tests/qbe-mir/tierup.sh (its own recursion's return addresses change in mid-recursion)
tests=()
for t in "$root"/3rd/qbe/test/[!_]*.ssa "$root"/tests/qbe-mir/il/*.ssa; do
  [ "$(basename "$t")" = dark.ssa ] || tests+=("$t")
done
for t in 1 2; do
  sel=()
  [ "$t" = 1 ] && sel=("${tests[@]}")
  r=$(QBEMIR_OSR=1 QBEMIR_TIERUP=$t QBE_MIR_FLAGS="--sljit ${QBE_MIR_FLAGS:-}" "$root/tests/qbe-mir/run.sh" "${sel[@]}" 2>&1)
  echo "QBEMIR_OSR=1 QBEMIR_TIERUP=$t --sljit: $(tail -1 <<<"$r")"
  grep -q ' 0 failed' <<<"$(tail -1 <<<"$r")" || { grep FAIL <<<"$r"; fail=1; }
done

${CC:-cc} -O2 -I "$root/tools/qbe-mir" "$d/bench.c" "$lib" -rdynamic -ldl -lm -lpthread -o "$tmp/bench" || exit 1
for fa in "kdot 50" "kmatmul 2" "kcollatz 5"; do
  # shellcheck disable=SC2086
  b=$("${x[@]}" "$tmp/bench" O2 1 "$d/kernels.ssa" -- $fa 1 | sed 's/.* = \([-0-9]*\) in .*/\1/')
  for t in 3 100 20000; do
    # shellcheck disable=SC2086
    out=$(QBEMIR_OSR=1 QBEMIR_TIERUP=$t "${x[@]}" "$tmp/bench" sljit 1 "$d/kernels.ssa" -- $fa 1)
    a=$(sed 's/.* = \([-0-9]*\) in .*/\1/' <<<"$out")
    n=$(sed -n 's/.*(osr: \([0-9]*\) made.*/\1/p' <<<"$out")
    if [ -n "$a" ] && [ "$a" = "$b" ] && [ "${n:-0}" -gt 0 ]; then echo "${fa% *} once at $t: $a ($n continuation; as MIR's)"
    else echo "${fa% *} once at $t: FAIL ($a, $n continuations; MIR $b)"; fail=1; fi
  done
done

${CXX:-g++} -O2 -I "$root/tools/qbe-mir" "$d/eh-host.cpp" "$lib" -rdynamic -ldl -lm -lpthread -o "$tmp/eh-host" || exit 1
for t in 2 500; do
  if QBEMIR_OSR=1 QBEMIR_TIERUP=$t "${x[@]}" "$tmp/eh-host" "$d/eh.ssa" sljit > /dev/null; then echo "exceptions through sljit's frames at $t: ok"
  else echo "exceptions through sljit's frames at $t: FAIL"; fail=1; fi
done
${CXX:-g++} -O2 -I "$root/tools/qbe-mir" "$d/tier-host.cpp" "$lib" -rdynamic -ldl -lm -lpthread -o "$tmp/tier-host" || exit 1
for t in 1 5 100; do
  if out=$(QBEMIR_OSR=1 QBEMIR_TIERUP=$t "${x[@]}" "$tmp/tier-host" "$d/kernels.ssa" "$d/eh-tier.ssa" "$d/eh-pad-tier.ssa"); then echo "tier-host's threads at $t: ok"
  else echo "tier-host's threads at $t: FAIL: $out"; fail=1; fi
done

if command -v ruby >/dev/null; then
  bad=0 made=0
  for n in $(seq 1 "${QBEMIR_FUZZ:-20}"); do
    ruby "$d/fuzz.rb" "$n" > "$tmp/f.ssa"
    a=$("${x[@]}" "$qmdir/qbemir-run" --eager -O0 "$tmp/f.ssa" 2>&1)
    for t in 1 3 40; do
      b=$(QBEMIR_OSR=1 QBEMIR_TIERUP=$t "${x[@]}" "$qmdir/qbemir-run" --time -O0 --sljit "$tmp/f.ssa" 2>"$tmp/f.err")
      m=$(sed -n 's/.*replacement made \([0-9]*\) cont.*/\1/p' "$tmp/f.err")
      made=$((made + ${m:-0}))
      [ -n "$a" ] && [ "$a" = "$b" ] || { echo "random IL: FAIL seed $n (QBEMIR_TIERUP=$t)"; bad=1 fail=1; }
    done
  done
  [ $bad -eq 0 ] && echo "random IL (${QBEMIR_FUZZ:-20} seeds, $made continuations): ok"
fi

r=$(QBEMIR_OSR=1 QBEMIR_TIERUP=2 QBE_MIR_FLAGS="--sljit ${QBE_MIR_FLAGS:-}" "$root/tests/qbe-mir/cache.sh" 2>&1)
echo "the code cache: $(tail -1 <<<"$r")"
grep -q ' 0 failed' <<<"$(tail -1 <<<"$r")" || { grep FAIL <<<"$r"; fail=1; }

if [ "${1:-}" = "--bench" ]; then
  ir() {   # the process's instruction count, when valgrind is there
    command -v valgrind >/dev/null || return 0
    "$@" >/dev/null 2>"$tmp/vg" < /dev/null
    sed -n 's/.*Collected : \([0-9]*\).*/, \1 instructions/p' "$tmp/vg"
  }
  echo "the kernels, each called once (the call's time; the process's instructions under callgrind):"
  for fa in "kdot 20000" "kmatmul 100" "kcollatz 300"; do
    for m in "sljit alone:QBEMIR_TIERUP=0:sljit" "tiered:QBEMIR_OSR=0:sljit" "tiered, QBEMIR_OSR=1:QBEMIR_OSR=1:sljit" \
             "MIR -O2 alone:QBEMIR_OSR=0:O2"; do
      IFS=: read -r label e mode <<<"$m"
      t=
      for _ in 1 2 3 4 5 6 7; do   # (the best of 7 processes)
        # shellcheck disable=SC2086
        u=$(env "$e" "${x[@]}" "$tmp/bench" "$mode" 1 "$d/kernels.ssa" -- $fa 1 | sed -n 's/.* in \([0-9.]*\) ms (1 calls.*/\1/p')
        t=$(awk -v a="${t:-1e9}" -v b="$u" 'BEGIN { print (b < a) ? b : a }')
      done
      # shellcheck disable=SC2086
      i=$(ir env "$e" valgrind --tool=callgrind --smc-check=all --callgrind-out-file=/dev/null "$tmp/bench" "$mode" 1 "$d/kernels.ssa" -- $fa 1)
      printf '  %-14s %-22s %7s ms%s\n' "${fa% *}(${fa#* })" "$label" "$t" "$i"
    done
  done
fi
[ $fail -eq 0 ]
