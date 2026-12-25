#!/usr/bin/env bash
# qbemir's tiering from the sljit tier to MIR (docs/notes/qbe-mir.md, "sljit tier", "Tiering"), at low counts
# (QBEMIR_TIERUP), so that most sljit functions are made again by MIR while they run:
#   - QBE's tests (tests/qbe-mir/run.sh) with --sljit at QBEMIR_TIERUP=1 (each on its first call), linked lazily and
#     eagerly, and at 2;
#   - the kernels of tests/qbe-mir/sljit/kernels.ssa at 1, 2 and 100 against -O2's results (and tiering happened);
#   - exceptions through sljit's frames (sljit/eh-host.cpp) at 1, 2 and 500;
#   - sljit/tier-host.cpp at 1, 5 and 100: the kernels in four threads at once (tier-ups racing), and exceptions through
#     frames of both versions of a function (sljit/eh-tier.ssa) in four threads, and landing pads in a tiered function,
#     caught in either version (sljit/eh-pad-tier.ssa);
#   - tiering in the background (QBEMIR_TIERBG=1): QBE's tests at 1, kernels called often, eh-host, tier-host.
#   tests/qbe-mir/tierup.sh [--bench]     build first: scripts/setup-qbe-mir.sh
# --bench also prints the measurements of the note: the kernels' run times with sljit alone (QBEMIR_TIERUP=0), tiered
# (the default count) and MIR -O2, and the time to make the code of 500 functions with and without tiering.
set -uo pipefail
root=$(cd "$(dirname "$0")/../.." && pwd)
. "$root/tests/qbe-mir/arch.sh"
lib=$qmdir/libqbemir.a
[ -f "$lib" ] || { echo "qbe-mir tierup: ${lib#$root/} is not built (scripts/setup-qbe-mir.sh)" >&2; exit 2; }
x=(${qmexec[@]+"${qmexec[@]}"})   # runs the programs built here
tmp=$(mktemp -d)
trap 'rm -rf "$tmp"' EXIT
d=$root/tests/qbe-mir/sljit
fail=0

# dark.ssa compares the return addresses of its own recursive calls: at 1 its first call tiers it, the deeper calls
# return into MIR's code, not sljit's, and it recurses once more (at 2 and above it is right)
tests=()
for t in "$root"/3rd/qbe/test/[!_]*.ssa "$root"/tests/qbe-mir/il/*.ssa; do
  [ "$(basename "$t")" = dark.ssa ] || tests+=("$t")
done
for c in "1 --sljit" "1 --sljit --eager" "2 --sljit"; do
  sel=()
  [ "${c%% *}" = 1 ] && sel=("${tests[@]}")
  r=$(QBEMIR_TIERUP=${c%% *} QBE_MIR_FLAGS="${c#* } ${QBE_MIR_FLAGS:-}" "$root/tests/qbe-mir/run.sh" ${sel[@]+"${sel[@]}"} 2>&1)
  echo "QBEMIR_TIERUP=${c%% *} ${c#* }: $(tail -1 <<<"$r")"
  grep -q ' 0 failed' <<<"$(tail -1 <<<"$r")" || { grep FAIL <<<"$r"; fail=1; }
done

${CC:-cc} -O2 -I "$root/tools/qbe-mir" "$d/bench.c" "$lib" -rdynamic -ldl -lm -lpthread -o "$tmp/bench" || exit 1
for fa in "kdot 50" "kmatmul 2" "kcollatz 5" "kfib 20"; do
  # shellcheck disable=SC2086
  b=$(${x[@]+"${x[@]}"} "$tmp/bench" O2 1 "$d/kernels.ssa" -- $fa | sed 's/.* = \([-0-9]*\) in .*/\1/')
  for t in 1 2 100; do
    # shellcheck disable=SC2086
    out=$(QBEMIR_TIERUP=$t ${x[@]+"${x[@]}"} "$tmp/bench" sljit 1 "$d/kernels.ssa" -- $fa)
    a=$(sed 's/.* = \([-0-9]*\) in .*/\1/' <<<"$out")
    n=$(sed -n 's/.*(tiered \([0-9]*\) in.*/\1/p' <<<"$out")
    if [ -n "$a" ] && [ "$a" = "$b" ] && [ "${n:-0}" -gt 0 ]; then echo "${fa% *} at $t: $a (tiered $n; as MIR's)"
    else echo "${fa% *} at $t: FAIL (tiered $a, $n functions; MIR $b)"; fail=1; fi
  done
done

${CXX:-g++} -O2 -I "$root/tools/qbe-mir" "$d/eh-host.cpp" "$lib" -rdynamic -ldl -lm -lpthread -o "$tmp/eh-host" || exit 1
for t in 1 2 500; do
  if QBEMIR_TIERUP=$t ${x[@]+"${x[@]}"} "$tmp/eh-host" "$d/eh.ssa" sljit > /dev/null; then echo "exceptions through sljit's frames at $t: ok"
  else echo "exceptions through sljit's frames at $t: FAIL"; fail=1; fi
done

${CXX:-g++} -O2 -I "$root/tools/qbe-mir" "$d/tier-host.cpp" "$lib" -rdynamic -ldl -lm -lpthread -o "$tmp/tier-host" || exit 1
for t in 1 5 100; do
  if out=$(QBEMIR_TIERUP=$t ${x[@]+"${x[@]}"} "$tmp/tier-host" "$d/kernels.ssa" "$d/eh-tier.ssa" "$d/eh-pad-tier.ssa"); then echo "threads at $t: ok: $(tr '\n' ' ' <<<"$out")"
  else echo "threads at $t: FAIL: $out"; fail=1; fi
done

# tiering in the background (QBEMIR_TIERBG=1): the same results; how many functions are made by the end varies, except
# that a kernel called often enough is
r=$(QBEMIR_TIERBG=1 QBEMIR_TIERUP=1 QBE_MIR_FLAGS="--sljit ${QBE_MIR_FLAGS:-}" "$root/tests/qbe-mir/run.sh" "${tests[@]}" 2>&1)
echo "QBEMIR_TIERBG=1 QBEMIR_TIERUP=1 --sljit: $(tail -1 <<<"$r")"
grep -q ' 0 failed' <<<"$(tail -1 <<<"$r")" || { grep FAIL <<<"$r"; fail=1; }
for fa in "kdot 1 3000" "kfib 15 3000"; do
  # shellcheck disable=SC2086
  b=$(${x[@]+"${x[@]}"} "$tmp/bench" O2 1 "$d/kernels.ssa" -- ${fa% *} 1 | sed 's/.* = \([-0-9]*\) in .*/\1/')
  # shellcheck disable=SC2086
  out=$(QBEMIR_TIERBG=1 QBEMIR_TIERUP=100 ${x[@]+"${x[@]}"} "$tmp/bench" sljit 1 "$d/kernels.ssa" -- $fa)
  a=$(sed 's/.* = \([-0-9]*\) in .*/\1/' <<<"$out")
  n=$(sed -n 's/.*(tiered \([0-9]*\) in.*/\1/p' <<<"$out")
  if [ -n "$a" ] && [ "$a" = "$b" ] && [ "${n:-0}" -gt 0 ]; then echo "${fa%% *} in the background: $a (tiered $n; as MIR's)"
  else echo "${fa%% *} in the background: FAIL (tiered $a, $n functions; MIR $b)"; fail=1; fi
done
if QBEMIR_TIERBG=1 QBEMIR_TIERUP=500 ${x[@]+"${x[@]}"} "$tmp/eh-host" "$d/eh.ssa" sljit > /dev/null; then echo "exceptions in the background: ok"
else echo "exceptions in the background: FAIL"; fail=1; fi
for t in 1 5; do
  if out=$(QBEMIR_TIERBG=1 QBEMIR_TIERUP=$t ${x[@]+"${x[@]}"} "$tmp/tier-host" "$d/kernels.ssa" "$d/eh-tier.ssa" "$d/eh-pad-tier.ssa"); then echo "threads in the background at $t: ok"
  else echo "threads in the background at $t: FAIL: $out"; fail=1; fi
done

if [ "${1:-}" = "--bench" ]; then
  for n in $(seq 1 100); do
    sed "s/\\\$\\(kdot\\|kmatmul\\|kcollatz\\|kfib\\|fib\\)\\b/\$\\1_$n/g" "$d/kernels.ssa"
  done > "$tmp/big.ssa"
  echo "the code of 500 functions (100 copies of kernels.ssa), best of 20:"
  QBEMIR_TIERUP=0 ${x[@]+"${x[@]}"} "$tmp/bench" sljit 20 "$tmp/big.ssa" | sed 's/^/  QBEMIR_TIERUP=0: /'
  ${x[@]+"${x[@]}"} "$tmp/bench" sljit 20 "$tmp/big.ssa" | sed 's/^/  tiering:         /'
  ${x[@]+"${x[@]}"} "$tmp/bench" O2 5 "$tmp/big.ssa" | sed 's/^/  MIR alone:       /'
  echo "the kernels (5 calls: all of them, the first, the best):"
  for fa in "kdot 20000" "kmatmul 100" "kcollatz 300" "kfib 32"; do
    # shellcheck disable=SC2086
    QBEMIR_TIERUP=0 ${x[@]+"${x[@]}"} "$tmp/bench" sljit 1 "$d/kernels.ssa" -- $fa 5 | sed 's/^/  QBEMIR_TIERUP=0: /'
    # shellcheck disable=SC2086
    ${x[@]+"${x[@]}"} "$tmp/bench" sljit 1 "$d/kernels.ssa" -- $fa 5 | sed 's/^/  tiering:         /'
    # shellcheck disable=SC2086
    ${x[@]+"${x[@]}"} "$tmp/bench" O2 1 "$d/kernels.ssa" -- $fa 5 | sed 's/^/  MIR alone:       /'
  done
fi
[ $fail -eq 0 ]
