#!/usr/bin/env bash
# qbemir's sljit tier (docs/notes/qbe-mir.md, "sljit tier"; tools/qbe-mir/qbesljit.c):
#   - QBE's tests (tests/qbe-mir/run.sh) with --sljit, linked lazily and eagerly, and with QBEMIR_SLJIT_FORCE (every
#     function of their IL must be sljit's: a refusal is an error);
#   - an exception thrown below sljit's frames and caught above them (tests/qbe-mir/sljit/eh-host.cpp);
#   - the kernels of tests/qbe-mir/sljit/kernels.ssa give the same results by sljit and by MIR;
#   - so does random IL (tests/qbe-mir/sljit/fuzz.rb; QBEMIR_FUZZ: how many programs, 20 by default).
#   tests/qbe-mir/sljit.sh [--bench] [--cases]     build first: scripts/setup-qbe-mir.sh
# --bench also prints the measurements of the note: the time to make the code of 100 copies of the kernels (500
# functions) and the kernels' run times, by sljit and by MIR at levels 0, 1 and 2. --cases also runs Path B's C++
# (tests/qbe-mir/cases.sh, which needs a Path B nfcxx) with --sljit, lazily and eagerly.
set -uo pipefail
root=$(cd "$(dirname "$0")/../.." && pwd)
. "$root/tests/qbe-mir/arch.sh"
lib=$qmdir/libqbemir.a
[ -f "$lib" ] || { echo "qbe-mir sljit: ${lib#$root/} is not built (scripts/setup-qbe-mir.sh)" >&2; exit 2; }
x=(${qmexec[@]+"${qmexec[@]}"})   # runs the programs built here
tmp=$(mktemp -d)
trap 'rm -rf "$tmp"' EXIT
d=$root/tests/qbe-mir/sljit
fail=0

for flags in "--sljit" "--sljit --eager"; do
  r=$(QBE_MIR_FLAGS="$flags ${QBE_MIR_FLAGS:-}" "$root/tests/qbe-mir/run.sh" 2>&1)
  echo "$flags: $(tail -1 <<<"$r")"
  grep -q ' 0 failed' <<<"$(tail -1 <<<"$r")" || { grep FAIL <<<"$r"; fail=1; }
done
# (tests/qbe-mir/sljit/refused-<arch>: the tests with a function the target's sljit tier leaves to MIR by design)
sel=()
if [ -f "$d/refused-$qmarch" ]; then
  for t in "$root"/3rd/qbe/test/[!_]*.ssa "$root"/tests/qbe-mir/il/*.ssa; do
    grep -qx "$(basename "$t")" "$d/refused-$qmarch" || sel+=("$t")
  done
fi
r=$(QBEMIR_SLJIT_FORCE=1 QBE_MIR_FLAGS="--sljit ${QBE_MIR_FLAGS:-}" "$root/tests/qbe-mir/run.sh" ${sel[@]+"${sel[@]}"} 2>&1)
echo "--sljit, all functions sljit's (QBEMIR_SLJIT_FORCE): $(tail -1 <<<"$r")"
grep -q ' 0 failed' <<<"$(tail -1 <<<"$r")" || { grep -A2 FAIL <<<"$r"; fail=1; }

# frame records across the tiers: some of frame_chain.ssa's functions sent to MIR (QBEMIR_SLJIT_MIR)
for m in up1,top up2,ra mid top,ra,mid up1,up2,ra,mid; do
  r=$(QBEMIR_SLJIT_MIR=$m QBE_MIR_FLAGS="--sljit ${QBE_MIR_FLAGS:-}" "$root/tests/qbe-mir/run.sh" "$root/tests/qbe-mir/il/frame_chain.ssa" 2>&1)
  grep -q ' 0 failed' <<<"$(tail -1 <<<"$r")" || { echo "frame_chain.ssa with $m MIR's: FAIL"; grep FAIL <<<"$r"; fail=1; }
done
echo "frame_chain.ssa with some functions MIR's: done"

${CXX:-g++} -O2 -I "$root/tools/qbe-mir" "$d/eh-host.cpp" "$lib" -rdynamic -ldl -lm -lpthread -o "$tmp/eh-host" || exit 1
if ${x[@]+"${x[@]}"} "$tmp/eh-host" "$d/eh.ssa" sljit; then echo "exceptions through sljit's frames: ok"; else echo "exceptions through sljit's frames: FAIL"; fail=1; fi
mkdir "$tmp/ehc"   # the same from qbemir's code cache: filled, then the whole image loaded
if ${x[@]+"${x[@]}"} "$tmp/eh-host" "$d/eh.ssa" sljit "$tmp/ehc" >/dev/null && r=$(${x[@]+"${x[@]}"} "$tmp/eh-host" "$d/eh.ssa" sljit "$tmp/ehc") &&
   grep -q "from the cache's image" <<<"$r"; then echo "exceptions through sljit's frames, from the code cache: ok"
else echo "exceptions through sljit's frames, from the code cache: FAIL: $r"; fail=1; fi

${CC:-cc} -O2 -I "$root/tools/qbe-mir" "$d/bench.c" "$lib" -rdynamic -ldl -lm -lpthread -o "$tmp/bench" || exit 1
for fa in "kdot 50" "kmatmul 2" "kcollatz 5" "kfib 20"; do
  # shellcheck disable=SC2086
  a=$(${x[@]+"${x[@]}"} "$tmp/bench" sljit 1 "$d/kernels.ssa" -- $fa | sed 's/.* = \([-0-9]*\) in .*/\1/')
  # shellcheck disable=SC2086
  b=$(${x[@]+"${x[@]}"} "$tmp/bench" O2 1 "$d/kernels.ssa" -- $fa | sed 's/.* = \([-0-9]*\) in .*/\1/')
  if [ -n "$a" ] && [ "$a" = "$b" ]; then echo "${fa% *}: $a (sljit and MIR agree)"; else echo "${fa% *}: FAIL (sljit $a, MIR $b)"; fail=1; fi
done

# random IL (sljit/fuzz.rb) by sljit, by sljit tiered up on the way, and by MIR
if command -v ruby >/dev/null; then
  bad=0
  for n in $(seq 1 "${QBEMIR_FUZZ:-20}"); do
    ruby "$d/fuzz.rb" "$n" > "$tmp/f.ssa"
    a=$(${x[@]+"${x[@]}"} "$qmdir/qbemir-run" --eager -O0 "$tmp/f.ssa" 2>&1)
    for t in 0 3; do
      b=$(QBEMIR_TIERUP=$t QBEMIR_SLJIT_FORCE=1 ${x[@]+"${x[@]}"} "$qmdir/qbemir-run" -O0 --sljit "$tmp/f.ssa" 2>&1)
      [ -n "$a" ] && [ "$a" = "$b" ] || { echo "random IL: FAIL seed $n (QBEMIR_TIERUP=$t)"; bad=1 fail=1; }
    done
  done
  [ $bad -eq 0 ] && echo "random IL (${QBEMIR_FUZZ:-20} seeds): ok"
fi

if [[ " $* " == *" --cases "* ]]; then
  for flags in "--sljit" "--sljit --eager"; do
    r=$(QBE_MIR_FLAGS="$flags ${QBE_MIR_FLAGS:-}" "$root/tests/qbe-mir/cases.sh" 2>&1)
    echo "cases.sh $flags: $(tail -1 <<<"$r")"
    grep -q ' 0 failed' <<<"$(tail -1 <<<"$r")" || { grep FAIL <<<"$r"; fail=1; }
  done
fi

if [[ " $* " == *" --bench "* ]]; then
  for n in $(seq 1 100); do
    sed "s/\\\$\\(kdot\\|kmatmul\\|kcollatz\\|kfib\\|fib\\)\\b/\$\\1_$n/g" "$d/kernels.ssa"
  done > "$tmp/big.ssa"
  echo "the code of 500 functions (100 copies of kernels.ssa), best of 10:"
  for m in sljit O0 O1 O2; do ${x[@]+"${x[@]}"} "$tmp/bench" $m 10 "$tmp/big.ssa"; done
  echo "the kernels (best of 3 runs):"
  for fa in "kdot 20000" "kmatmul 100" "kcollatz 300" "kfib 32"; do
    # shellcheck disable=SC2086
    for m in sljit O0 O1 O2; do ${x[@]+"${x[@]}"} "$tmp/bench" $m 5 "$d/kernels.ssa" -- $fa; done
  done
fi
[ $fail -eq 0 ]
