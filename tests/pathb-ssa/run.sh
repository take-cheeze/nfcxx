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
# (life-start $"x"): x has no value from an earlier round, so the loop's head has one phi less than without the marker
f=tests/pathb-ssa/cases/fresh_local.ir
with=$(pathb_ssa "$f" | grep -o '(phi ' | wc -l); without=$(pathb_ssa <(sed '/life-start/d' "$f") | grep -o '(phi ' | wc -l)
if [ "$with" -gt 0 ] && [ "$with" -lt "$without" ]; then echo "ok   life-start ends a value: $without phis, $with with it"
else echo "FAIL life-start: $without phis without it, $with with it"; fail=1; fi
# A register that is read on a path that did not define it (mrbbc's lowering, behind a flag that says which path it was) is a
# variable: the function converts and verifies, with a phi where the paths meet.
f=tests/pathb-ssa/cases/undominated_let.ir
if out=$(pathb_ssa "$f" 2>&1) && grep -q '(phi ' <<< "$out"; then echo "ok   undominated_let: a variable"
else echo "FAIL undominated_let: $(head -n 2 <<< "$out")"; fail=1; fi
# --gc-data: an object of the unit's own that nothing names is not in the IL; without the option it is.
f=tests/pathb-ssa/cases/gc_data.ir; il=$(mktemp)
all=$(scripts/pathb-ssa-build --il="$il" --il-only "$f" && grep -c '^data ' "$il")
kept=$(scripts/pathb-ssa-build --gc-data --il="$il" --il-only "$f" && grep '^data ' "$il" | cut -d' ' -f2 | tr '\n' ' ')
rm -f "$il"
if [ "$all" = 2 ] && [ "$kept" = '$named ' ]; then echo "ok   gc_data: the unnamed object is left out"
else echo "FAIL gc_data: $all objects without the option (want 2), with it: $kept"; fail=1; fi
# Jump threading: the arms that set a constant jump over the test it decides (the test left is that of the arm that sets a
# value), and a truth value is not tested again as a long.
f=tests/pathb-ssa/cases/thread_jumps.ir
out=$(pathb_ssa "$f"); n=$(grep -c '(condbr ' <<< "$out"); r=$(grep -c '(iconv long ' <<< "$out")
if [ "$n" = 4 ] && [ "$r" = 0 ]; then echo "ok   thread_jumps: 4 tests, no truth value tested again"
else echo "FAIL thread_jumps: $n tests (want 4), $r truth values as long (want 0)"; fail=1; fi
# Null checks: one of a pointer that may be null stays (an unchecked base plus an index, a phi that null reaches, a base
# checked on one path only), one of an address made from a checked pointer goes.
f=tests/pathb-ssa/cases/null_checks.ir
got=$(pathb_ssa "$f" | awk '/ssa-function/ {n = $2} /\(nonnull/ {c[n]++} END {print c["\"kept\""], c["\"dropped\""]}')
if [ "$got" = "4 1" ]; then echo "ok   null_checks: 4 needed ones kept, 1 of 3 left where a check covers the others"
else echo "FAIL null_checks: kept and dropped have $got checks, want 4 1"; fail=1; fi
# `goto *table[op]` from one constant table is a switch on the index (from 0) in main; "kept" has a constant index and a label
# that its table does not have, and keeps the switches on the labels' numbers (from 1).
f=tests/pathb-ssa/cases/dispatch_table.ir
got=$(pathb_ssa "$f" | awk '/ssa-function/ {n = $2} /\(switch/ {c[n " " $4]++} END {print c["\"kept\" 1"], c["\"main\" 0"], length(c)}')
if [ "$got" = "2 5 2" ]; then echo "ok   dispatch_table: 5 switches on the index, 2 on the labels' numbers"
else echo "FAIL dispatch_table: got $got, want 2 5 2"; fail=1; fi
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
weak=$(mktemp -d)
if ! PATHB_QBE_TARGET=arm64 ruby scripts/pathb-ssa-build --no-pie tests/pathb-ssa/weak_absent.ir > "$weak/w.s" 2> "$weak/err"; then
  echo "FAIL weak_absent: $(head -3 "$weak/err")"; fail=1
elif ! grep -q ':got:w$' "$weak/w.s" || grep -q 'adrp.*[[:space:]]w$' "$weak/w.s"; then echo "FAIL weak_absent: w is not read through the GOT"; fail=1
elif [ "$(uname -s)-$(uname -m)" = Linux-aarch64 ] && ! { cc -no-pie "$weak/w.s" -o "$weak/w" && "$weak/w"; }; then echo "FAIL weak_absent: run"; fail=1
else echo "ok   weak_absent: an absent weak function is null with --no-pie on arm64"; fi
rm -rf "$weak"
exit $fail
