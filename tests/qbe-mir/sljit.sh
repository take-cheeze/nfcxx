#!/usr/bin/env bash
# qbemir's sljit tier (docs/notes/qbe-mir.md, "sljit tier"; tools/qbe-mir/qbesljit.c):
#   - QBE's tests (tests/qbe-mir/run.sh) with --sljit, linked lazily and eagerly, and with QBEMIR_SLJIT_FORCE (every
#     function of their IL must be sljit's: a refusal is an error);
#   - an exception thrown below sljit's frames and caught above them (tests/qbe-mir/sljit/eh-host.cpp);
#   - the kernels of tests/qbe-mir/sljit/kernels.ssa give the same results by sljit and by MIR.
#   tests/qbe-mir/sljit.sh [--bench] [--cases]     build first: scripts/setup-qbe-mir.sh
# --bench also prints the measurements of the note: the time to make the code of 100 copies of the kernels (500
# functions) and the kernels' run times, by sljit and by MIR at levels 0, 1 and 2. --cases also runs Path B's C++
# (tests/qbe-mir/cases.sh, which needs a Path B nfcxx) with --sljit, lazily and eagerly.
set -uo pipefail
root=$(cd "$(dirname "$0")/../.." && pwd)
. "$root/tests/qbe-mir/arch.sh"   # QBEMIR_ARCH: another target, its programs run under qemu
lib=$qmdir/libqbemir.a
[ -f "$lib" ] || { echo "qbe-mir sljit: $lib is not built (scripts/setup-qbe-mir.sh)" >&2; exit 2; }
tmp=$(mktemp -d)
trap 'rm -rf "$tmp"' EXIT
d=$root/tests/qbe-mir/sljit
fail=0

for flags in "--sljit" "--sljit --eager"; do
  r=$(QBE_MIR_FLAGS="$flags ${QBE_MIR_FLAGS:-}" "$root/tests/qbe-mir/run.sh" 2>&1)
  echo "$flags: $(tail -1 <<<"$r")"
  grep -q ' 0 failed' <<<"$(tail -1 <<<"$r")" || { grep FAIL <<<"$r"; fail=1; }
done
r=$(QBEMIR_SLJIT_FORCE=1 QBE_MIR_FLAGS="--sljit ${QBE_MIR_FLAGS:-}" "$root/tests/qbe-mir/run.sh" 2>&1)
echo "--sljit, all functions sljit's (QBEMIR_SLJIT_FORCE): $(tail -1 <<<"$r")"
if [ "$qmarch" = x86_64 ]; then
  grep -q ' 0 failed' <<<"$(tail -1 <<<"$r")" || { grep -A2 FAIL <<<"$r"; fail=1; }
else
  # another target: calls and parameters beyond sljit's own (more than 4, aggregates, variadic, env) are MIR's, so
  # QBEMIR_SLJIT_FORCE refuses those tests; any other failure counts
  nf=$(grep -c '^FAIL' <<<"$r") nr=$(grep -c 'the sljit tier refuses it' <<<"$r")
  echo "  ($nr of the $nf failures are refusals of calls or parameters beyond sljit's own on $qmarch)"
  [ "$nf" -eq "$nr" ] || { grep -A2 FAIL <<<"$r" | grep -v 'refuses it'; fail=1; }
fi

${CXX:-g++} -O2 -I "$root/tools/qbe-mir" "$d/eh-host.cpp" "$lib" -rdynamic -ldl -lm -lpthread -o "$tmp/eh-host" || exit 1
if "${qmemu[@]}" "$tmp/eh-host" "$d/eh.ssa" sljit; then echo "exceptions through sljit's frames: ok"; else echo "exceptions through sljit's frames: FAIL"; fail=1; fi

${CC:-cc} -O2 -I "$root/tools/qbe-mir" "$d/bench.c" "$lib" -rdynamic -ldl -lm -lpthread -o "$tmp/bench" || exit 1
for fa in "kdot 50" "kmatmul 2" "kcollatz 5" "kfib 20"; do
  # shellcheck disable=SC2086
  a=$("${qmemu[@]}" "$tmp/bench" sljit 1 "$d/kernels.ssa" -- $fa | sed 's/.* = \([-0-9]*\) in .*/\1/')
  # shellcheck disable=SC2086
  b=$("${qmemu[@]}" "$tmp/bench" O2 1 "$d/kernels.ssa" -- $fa | sed 's/.* = \([-0-9]*\) in .*/\1/')
  if [ -n "$a" ] && [ "$a" = "$b" ]; then echo "${fa% *}: $a (sljit and MIR agree)"; else echo "${fa% *}: FAIL (sljit $a, MIR $b)"; fail=1; fi
done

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
  for m in sljit O0 O1 O2; do "${qmemu[@]}" "$tmp/bench" $m 10 "$tmp/big.ssa"; done
  echo "the kernels (best of 3 runs):"
  for fa in "kdot 20000" "kmatmul 100" "kcollatz 300" "kfib 32"; do
    # shellcheck disable=SC2086
    for m in sljit O0 O1 O2; do "${qmemu[@]}" "$tmp/bench" $m 5 "$d/kernels.ssa" -- $fa; done
  done
fi
[ $fail -eq 0 ]
