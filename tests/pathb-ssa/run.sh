#!/usr/bin/env bash
# Path B SSA regression (docs/notes/pathb-ssa.md, scripts/pathb-ssa.rb).
#  1. Every stage 2 golden (tests/pathb-ir/*.ir) is converted and verified: single definitions, dominance of every use,
#     phi arguments per predecessor. A function the converter cannot model is reported as unconverted, not a failure.
#  2. Each tests/pathb-ssa/cases/NAME.ir runs `main` on the arguments of NAME.args ("ARGS => EXPECTED"): the SSA form
#     must return EXPECTED, and so must the structured form unless the interpreter does not model it (goto).
# No EDG build is needed: the goldens are the input. The verify pass runs each file once and sums its summaries.
cd "$(dirname "$0")/../.."
# The converter: its native mrbbc build when one is built and fresh (bundle exec ruby scripts/setup-mrbbc-scripts.rb
# --script=pathb-ssa), resolved once here instead of through scripts/mrb.rb's Ruby start for every case; else CRuby. The
# native build is itself an mrbbc program: the runtime settings meant for the programs under test are not its.
pathb_ssa_exe=$(ruby scripts/mrb.rb --which scripts/pathb-ssa.rb) || exit 1
pathb_ssa() {
  if [ -n "$pathb_ssa_exe" ]; then
    env -u MRBBC_GC_THRESHOLD -u MRBBC_GC_STATS "$pathb_ssa_exe" "$@"
  else
    ruby scripts/pathb-ssa.rb "$@"
  fi
}
fail=0
summary=
for f in tests/pathb-ir/*.ir tests/pathb-ssa/cases/*.ir; do
  if ! out=$(pathb_ssa --check "$f" 2>&1); then echo "FAIL verify $f"; echo "$out"; fail=1; fi
  summary+="$out"$'\n'
done
echo "ok   verify: $(printf '%s' "$summary" | awk '{f+=$2; c+=$4; p+=$6} END {printf "%d functions, %d converted, %d slots promoted", f, c, p}')"
for f in tests/pathb-ssa/cases/*.ir; do
  a=${f%.ir}.args
  [ -f "$a" ] || continue
  while read -r line; do
    [ -z "$line" ] && continue
    inp=${line%%=>*}; want=$(echo "${line##*=>}" | tr -d ' ')
    if ! got=$(pathb_ssa --run $inp "$f" 2>&1); then echo "FAIL run $f [$inp]: $got"; fail=1; continue; fi
    ssa=$(echo "$got" | sed -n 's/.*ssa=\([^ ]*\).*/\1/p'); st=$(echo "$got" | sed -n 's/.*structured=\([^ ]*\).*/\1/p')
    if [ "$ssa" != "$want" ] || { [ "$st" != unsupported ] && [ "$st" != "$want" ]; }; then
      echo "FAIL run $f [$inp]: want $want, got $got"; fail=1
    else
      echo "ok   run $f [$inp] -> $got"
    fi
  done < "$a"
done
# Address-taken slot: `n` (its address is stored into p) must stay in memory; the pointer slot p is promoted.
addr_taken=$(pathb_ssa tests/pathb-ssa/cases/addr_taken.ir)
if grep -q '(ssa-promoted "p")' <<< "$addr_taken" && grep -q '(slot "n" int 4 4)' <<< "$addr_taken"; then
  echo "ok   addr_taken: n stays in memory, p promoted"
else
  echo "FAIL addr_taken: promotion of an address-taken slot"; fail=1
fi
# arm64, --no-pie: the address of a weak function that may be absent is read through the GOT (adrp and add do not give 0). The program
# (`if (w) w(); if (&d) return d; return t != 0;` with weak w, d and `t = w`) is run where there is an arm64 machine for it.
if [ -x build/qbe/qbe ]; then
  weak=$(mktemp -d)
  if ! PATHB_QBE_TARGET=arm64 ruby scripts/pathb-ssa-build --no-pie tests/pathb-ssa/weak_absent.ir > "$weak/w.s" 2> "$weak/err"; then
    echo "FAIL weak_absent: $(head -3 "$weak/err")"; fail=1
  elif ! grep -q ':got:w$' "$weak/w.s" || grep -q 'adrp.*[[:space:]]w$' "$weak/w.s"; then echo "FAIL weak_absent: w is not read through the GOT"; fail=1
  elif [ "$(uname -s)-$(uname -m)" = Linux-aarch64 ] && ! { cc -no-pie "$weak/w.s" -o "$weak/w" && "$weak/w"; }; then echo "FAIL weak_absent: run"; fail=1
  else echo "ok   weak_absent: an absent weak function is null with --no-pie on arm64"; fi
  rm -rf "$weak"
fi
exit $fail
