#!/usr/bin/env bash
# Local lifetime checker: positive, negative, refusal, and frontend integration tests.
#   tests/pathb-borrow/run.sh   in one part for each processor, at the same time (JOBS: how many). The files of the loops are divided among the
#                               parts; what is not in a loop takes about half a minute, uses the files made before it, and runs in each.
#   SHARD=I SHARDS=N tests/pathb-borrow/run.sh   one of them alone (from 0)
set -euo pipefail
cd "$(dirname "$0")/../.."
if [ -z "${SHARDS:-}" ]; then
  export SHARDS=${JOBS:-$(nproc 2>/dev/null || sysctl -n hw.ncpu 2>/dev/null || echo 4)}
  ruby scripts/pathb-cg.rb > /dev/null   # (built once, before the parts ask for it)
  logs=$(mktemp -d); trap 'rm -rf "$logs"' EXIT
  parts=(); fail=0
  for ((i = 0; i < SHARDS; i++)); do SHARD=$i bash "$PWD/tests/pathb-borrow/run.sh" > "$logs/$i" 2>&1 & parts+=($!); done
  for ((i = 0; i < SHARDS; i++)); do wait "${parts[i]}" || { fail=1; echo "FAIL part $i of $SHARDS:"; }; cat "$logs/$i"; done
  [ "$fail" = 0 ] && echo "pathb-borrow: all $SHARDS parts passed"
  exit "$fail"
fi
case ${SHARD:-} in ''|*[!0-9]*) echo "SHARDS needs SHARD, 0 to $((SHARDS - 1))" >&2; exit 2 ;; esac
[ "$SHARD" -lt "$SHARDS" ] || { echo "no part $SHARD of $SHARDS" >&2; exit 2; }
turn=0
mine() { turn=$((turn + 1)); [ $((turn % SHARDS)) = "$SHARD" ]; }   # whether the next file of a loop is this part's
tmp=$(mktemp -d)
trap 'rm -rf "$tmp"' EXIT
codegen=${QBE:-$(ruby scripts/pathb-cg.rb)}   # (tools/pathb-cg, or a QBE)
pass=0
for src in tests/pathb-borrow/cases/*.ir; do
  mine || continue
  want=$(head -1 "${src%.ir}.expect")
  rc=0
  scripts/mrb.rb scripts/pathb-borrowck.rb "$src" > "$tmp/out" 2>&1 || rc=$?
  if [ "$rc" != "$want" ] || ! diff -u <(tail -n +2 "${src%.ir}.expect") "$tmp/out"; then
    echo "FAIL $src: expected exit $want, got $rc"
    cat "$tmp/out"
    exit 1
  fi
  echo "ok   $src"
  pass=$((pass + 1))
  if [ "$want" = 3 ]; then
    rc=0
    scripts/mrb.rb scripts/pathb-borrowck.rb --infer-loan-ends "$src" > "$tmp/out" 2>&1 || rc=$?
    if [ "$rc" != 3 ] || ! diff -u <(tail -n +2 "${src%.ir}.expect") "$tmp/out"; then
      echo "FAIL $src: inference must preserve refusal"
      exit 1
    fi
    echo "ok   $src (inference preserves refusal)"
    pass=$((pass + 1))
  fi
done
# --emitted-only checks the functions the QBE emitter keeps, in both loan modes (NAME.expect); without it every
# function is checked (NAME.all.expect, else NAME.expect).
for src in tests/pathb-borrow/emitted/*.ir; do
  mine || continue
  for options in "--emitted-only" "--emitted-only --infer-loan-ends" ""; do
    expected=${src%.ir}.expect
    [ -n "$options" ] || [ ! -f "${src%.ir}.all.expect" ] || expected=${src%.ir}.all.expect
    want=$(head -1 "$expected")
    rc=0
    scripts/mrb.rb scripts/pathb-borrowck.rb $options "$src" > "$tmp/out" 2>&1 || rc=$?
    if [ "$rc" != "$want" ] || ! diff -u <(tail -n +2 "$expected") "$tmp/out"; then
      echo "FAIL $src (${options:-all functions}): expected exit $want, got $rc"
      cat "$tmp/out"
      exit 1
    fi
    echo "ok   $src (${options:-all functions})"
    pass=$((pass + 1))
  done
done
# Lowered C++: EXIT and DIAG with --emitted-only (inferred summaries and loan ends), ALL the exit without it.
for src in tests/pathb-borrow/emitted/*.cpp; do
  mine || continue
  NFCXX_PATHB_BORROW=1 scripts/pathb-dump.rb --ir "$src" > "$tmp/source.ir" 2>/dev/null
  for options in "--emitted-only" ""; do
    want=$(sed -n 's,^// EXIT: ,,p' "$src"); pattern=$(sed -n 's,^// DIAG: ,,p' "$src")
    [ -n "$options" ] || { want=$(sed -n 's,^// ALL: ,,p' "$src"); pattern=""; }
    rc=0
    scripts/mrb.rb scripts/pathb-borrowck.rb $options --infer-summaries --infer-loan-ends "$tmp/source.ir" > "$tmp/out" 2>&1 || rc=$?
    if [ "$rc" != "$want" ] || ! grep -Fq -- "$pattern" "$tmp/out"; then
      echo "FAIL $src (${options:-all functions}): expected exit $want, got $rc"
      cat "$tmp/out"
      exit 1
    fi
    echo "ok   $src (${options:-all functions})"
    pass=$((pass + 1))
  done
done
# Reference members and external fields (docs/notes/pathb-borrowck.md, "Reference members", "External fields"): lowered
# C++ checked as the build gate checks it (the runtime, libc, string, heap, stdio, container and stdlib effects). EXIT and
# DIAG with --emitted-only, ALL the exit without it.
members_effects="--effects scripts/pathb-runtime.effects --effects scripts/pathb-libc.effects --effects scripts/pathb-string.effects
  --effects scripts/pathb-heap.effects --effects scripts/pathb-stdio.effects --effects scripts/pathb-containers.effects
  --effects scripts/pathb-stdlib.effects --effects scripts/pathb-sqlite.effects"
for src in tests/pathb-borrow/members/*.cpp; do
  mine || continue
  NFCXX_PATHB_BORROW=1 scripts/pathb-dump.rb --ir "$src" > "$tmp/source.ir" 2>/dev/null
  for options in "--emitted-only" ""; do
    want=$(sed -n 's,^// EXIT: ,,p' "$src"); pattern=$(sed -n 's,^// DIAG: ,,p' "$src")
    [ -n "$options" ] || { want=$(sed -n 's,^// ALL: ,,p' "$src"); pattern=""; }
    rc=0
    scripts/mrb.rb scripts/pathb-borrowck.rb $options --infer-summaries --infer-loan-ends $members_effects "$tmp/source.ir" > "$tmp/out" 2>&1 || rc=$?
    if [ "$rc" != "$want" ] || ! grep -Fq -- "$pattern" "$tmp/out"; then
      echo "FAIL $src (${options:-all functions}): expected exit $want, got $rc"
      cat "$tmp/out"
      exit 1
    fi
    echo "ok   $src (${options:-all functions})"
    pass=$((pass + 1))
  done
done
# Declared (held K OFF MODE) and (open) contracts, checked against their bodies (members/held_ok.cpp lowered, with the
# contracts inference gives it, one made open), are parsed alike by the checker, the QBE emitter and its oracle; a held
# form with another mode, or naming an argument that is not read or written, is malformed or refused by each.
decl=tests/pathb-borrow/members/declared.ir
rc=0; scripts/mrb.rb scripts/pathb-borrowck.rb --infer-loan-ends "$decl" > "$tmp/out" 2>&1 || rc=$?
[ "$rc" = 0 ] || { echo "FAIL $decl: the checker did not accept the declared held and open contracts"; cat "$tmp/out"; exit 1; }
for emitter in scripts/pathb-qbe-emit.rb tests/mruby/oracle/pathb-qbe-emit.rb; do
  rc=0; scripts/mrb.rb "$emitter" --no-prune "$decl" > "$tmp/out" 2>&1 || rc=$?
  [ "$rc" = 0 ] || { echo "FAIL $emitter rejected $decl"; cat "$tmp/out"; exit 1; }
done
for emitter in scripts/pathb-borrowck.rb scripts/pathb-qbe-emit.rb tests/mruby/oracle/pathb-qbe-emit.rb; do
  for bad in 's/(held 0 0 write)/(held 0 0 modify)/;held contract form' \
             's/(held 0 0 write)/(held 1 0 write)/;held effects require a read or write argument' \
             's/(noescape) (open)/(noescape) (ajar)/;closed or open effects'; do
    rc=0
    sed "${bad%%;*}" "$decl" > "$tmp/held-bad.ir"
    opt=--no-prune; [ "$emitter" != scripts/pathb-borrowck.rb ] || opt=--infer-loan-ends
    scripts/mrb.rb "$emitter" $opt "$tmp/held-bad.ir" > "$tmp/out" 2>&1 || rc=$?
    [ "$rc" != 0 ] && grep -Fq "${bad#*;}" "$tmp/out" || { echo "FAIL $emitter accepted a malformed contract ($bad)"; cat "$tmp/out"; exit 1; }
  done
  echo "ok   $emitter parses held and open contracts"
  pass=$((pass + 1))
done
# A base whose tail padding a later field reuses, (field "<base0>" OFF (struct "B") DATA) (docs/notes/pathb-borrowck.md, "Tail
# padding of a base"): the checker, the QBE emitter and its oracle accept the same records and reject the same ones (a data
# size that cuts a value of the base, one on a scalar, a field inside the base's data).
for emitter in scripts/pathb-borrowck.rb scripts/pathb-qbe-emit.rb tests/mruby/oracle/pathb-qbe-emit.rb; do
  opt=--no-prune; [ "$emitter" != scripts/pathb-borrowck.rb ] || opt=--infer-loan-ends
  for good in tail_base tail_base_nested; do
    rc=0; scripts/mrb.rb "$emitter" $opt tests/pathb-borrow/layouts/$good.ir > "$tmp/out" 2>&1 || rc=$?
    [ "$rc" = 0 ] || { echo "FAIL $emitter rejected layouts/$good.ir"; cat "$tmp/out"; exit 1; }
  done
  for bad in "tail_base_data;has a data size that is not its type's" "tail_base_scalar;has a data size that is not its type's" \
             'tail_base_overlap;overlapping semantic fields are unsupported'; do
    rc=0; scripts/mrb.rb "$emitter" $opt "tests/pathb-borrow/layouts/${bad%%;*}.ir" > "$tmp/out" 2>&1 || rc=$?
    [ "$rc" != 0 ] && grep -Fq "${bad#*;}" "$tmp/out" || { echo "FAIL $emitter accepted layouts/${bad%%;*}.ir"; cat "$tmp/out"; exit 1; }
  done
  echo "ok   $emitter reads a base cut to its data size"
  pass=$((pass + 1))
done
# Variadic calls: the printf contract (--effects scripts/pathb-stdio.effects) checks each tail argument. Lowered C++;
# EXIT is the checker's status (3 is a refusal, 1 an error), DIAG a substring of its message.
for src in tests/pathb-borrow/variadic/*.cpp; do
  mine || continue
  NFCXX_PATHB_BORROW=1 scripts/pathb-dump.rb --ir "$src" > "$tmp/source.ir"
  for options in "" "--infer-loan-ends"; do
    want=$(sed -n 's,^// EXIT: ,,p' "$src"); pattern=$(sed -n 's,^// DIAG: ,,p' "$src")
    rc=0
    scripts/mrb.rb scripts/pathb-borrowck.rb --effects scripts/pathb-stdio.effects $options "$tmp/source.ir" > "$tmp/out" 2>&1 || rc=$?
    if [ "$rc" != "$want" ] || ! grep -Fq -- "$pattern" "$tmp/out"; then
      echo "FAIL $src (${options:-explicit}): expected exit $want, got $rc"
      cat "$tmp/out"
      exit 1
    fi
    echo "ok   $src (${options:-explicit})"
    pass=$((pass + 1))
  done
done
# Success conditions ((success zero), (success arg K)): fread's and stat's outputs are initialized only where a test
# of the result says the call succeeded.
for src in tests/pathb-borrow/success/*.cpp; do
  mine || continue
  NFCXX_PATHB_BORROW=1 scripts/pathb-dump.rb --ir "$src" > "$tmp/source.ir"
  for options in "" "--infer-loan-ends"; do
    want=$(sed -n 's,^// EXIT: ,,p' "$src"); pattern=$(sed -n 's,^// DIAG: ,,p' "$src")
    rc=0
    scripts/mrb.rb scripts/pathb-borrowck.rb --effects scripts/pathb-stdio.effects --effects scripts/pathb-libc.effects \
      --effects scripts/pathb-string.effects --infer-summaries --emitted-only $options "$tmp/source.ir" > "$tmp/out" 2>&1 || rc=$?
    if [ "$rc" != "$want" ] || ! grep -Fq -- "$pattern" "$tmp/out"; then
      echo "FAIL $src (${options:-explicit}): expected exit $want, got $rc"
      cat "$tmp/out"
      exit 1
    fi
    scripts/mrb.rb scripts/pathb-qbe-emit.rb --no-prune "$tmp/source.ir" > /dev/null
    echo "ok   $src (${options:-explicit})"
    pass=$((pass + 1))
  done
done
# Inference is opt-in: compare each fixture with exact expectations in both modes.
for src in tests/pathb-borrow/inferred/*.ir; do
  mine || continue
  for mode in explicit inferred; do
    options=()
    [ "$mode" = explicit ] || options=(--infer-loan-ends)
    expected=${src%.ir}.$mode.expect
    want=$(head -1 "$expected")
    rc=0
    scripts/mrb.rb scripts/pathb-borrowck.rb "${options[@]}" "$src" > "$tmp/out" 2>&1 || rc=$?
    if [ "$rc" != "$want" ] || ! diff -u <(tail -n +2 "$expected") "$tmp/out"; then
      echo "FAIL $src ($mode): expected exit $want, got $rc"
      cat "$tmp/out"
      exit 1
    fi
    echo "ok   $src ($mode)"
    pass=$((pass + 1))
  done
done
# Value transfers are checked in explicit and inferred loan modes.
for src in tests/pathb-borrow/moves/*.ir tests/pathb-borrow/fields/*.ir tests/pathb-borrow/layouts/*.ir tests/pathb-borrow/drops/*.ir tests/pathb-borrow/calls/*.ir tests/pathb-borrow/returned/*.ir tests/pathb-borrow/verify/*.ir tests/pathb-borrow/index/*.ir tests/pathb-borrow/eh/*.ir tests/pathb-borrow/copy/*.ir tests/pathb-borrow/throws/*.ir tests/pathb-borrow/interior/*.ir; do
  mine || continue
  for mode in explicit inferred; do
    options=()
    expected=${src%.ir}.expect
    if [ "$mode" = inferred ]; then
      options=(--infer-loan-ends)
      [ ! -f "${src%.ir}.inferred.expect" ] || expected=${src%.ir}.inferred.expect
    fi
    want=$(head -1 "$expected")
    rc=0
    scripts/mrb.rb scripts/pathb-borrowck.rb "${options[@]}" "$src" > "$tmp/out" 2>&1 || rc=$?
    if [ "$rc" != "$want" ] || ! diff -u <(tail -n +2 "$expected") "$tmp/out"; then
      echo "FAIL $src ($mode): expected exit $want, got $rc"
      cat "$tmp/out"
      exit 1
    fi
    echo "ok   $src ($mode)"
    pass=$((pass + 1))
  done
done
# Summary inference is opt-in; each fixture runs with it in both loan modes.
for src in tests/pathb-borrow/summaries/*.ir; do
  mine || continue
  for mode in explicit inferred; do
    options=(--infer-summaries)
    [ "$mode" = explicit ] || options+=(--infer-loan-ends)
    expected=${src%.ir}.expect
    if [ -f "${src%.ir}.inferred.expect" ]; then # Rust IR without loan-end facts
      [ "$mode" = inferred ] || continue
      expected=${src%.ir}.inferred.expect
    fi
    want=$(head -1 "$expected")
    rc=0
    scripts/mrb.rb scripts/pathb-borrowck.rb "${options[@]}" "$src" > "$tmp/out" 2>&1 || rc=$?
    if [ "$rc" != "$want" ] || ! diff -u <(tail -n +2 "$expected") "$tmp/out"; then
      echo "FAIL $src ($mode): expected exit $want, got $rc"
      cat "$tmp/out"
      exit 1
    fi
    echo "ok   $src ($mode)"
    pass=$((pass + 1))
  done
done
# Real C++ lowering already emits decl/scope-end facts. Compare the checker
# against source expectations, and require accepted IR to remain emit-able.
for src in tests/pathb-borrow/cpp/*.cpp; do
  mine || continue
  NFCXX_PATHB_BORROW=1 scripts/pathb-dump.rb --ir "$src" > "$tmp/source.ir"
  rc=0
  scripts/mrb.rb scripts/pathb-borrowck.rb "$tmp/source.ir" > "$tmp/out" 2>&1 || rc=$?
  want=$(sed -n 's,^// EXIT: ,,p' "$src")
  pattern=$(sed -n 's,^// DIAG: ,,p' "$src")
  if [ "$rc" != "$want" ] || ! grep -Fq -- "$pattern" "$tmp/out"; then
    echo "FAIL $src: expected exit $want, got $rc"
    cat "$tmp/out"
    exit 1
  fi
  scripts/mrb.rb scripts/pathb-qbe-emit.rb --no-prune "$tmp/source.ir" > "$tmp/source.qbe"
  echo "ok   $src"
  pass=$((pass + 1))
done
# Summaries of functions defined in the module are checked against their bodies.
# The same lowered C++ verifies under correct summaries and fails under wrong ones.
NFCXX_PATHB_BORROW=1 scripts/pathb-dump.rb --ir tests/pathb-borrow/contracts/callees.cpp > "$tmp/callees.ir"
for effects in tests/pathb-borrow/contracts/*.effects; do
  { head -1 "$tmp/callees.ir"; cat "$effects"; tail -n +2 "$tmp/callees.ir"; } > "$tmp/contracted.ir"
  expected=${effects%.effects}.expect
  want=$(head -1 "$expected")
  for options in "" --infer-loan-ends; do
    rc=0
    scripts/mrb.rb scripts/pathb-borrowck.rb $options "$tmp/contracted.ir" > "$tmp/out" 2>&1 || rc=$?
    if [ "$rc" != "$want" ] || ! diff -u <(tail -n +2 "$expected") "$tmp/out"; then
      echo "FAIL $effects ${options:-explicit}: expected exit $want, got $rc"
      exit 1
    fi
  done
  scripts/mrb.rb scripts/pathb-qbe-emit.rb --no-prune "$tmp/contracted.ir" > "$tmp/contracted.qbe"
  echo "ok   $effects against lowered C++ bodies"
  pass=$((pass + 1))
done
# Inferred summaries let callers of lowered C++ callees be checked without
# annotations. Dropping the initializing call must expose the uninitialized use.
# The frontend prints the (borrow-layout ...) records of the structs involved.
NFCXX_PATHB_BORROW=1 scripts/pathb-dump.rb --ir tests/pathb-borrow/contracts/inferred.cpp > "$tmp/inferred0.layout.ir"
grep -Fqx '(borrow-layout (struct "Pair") 8 4 (field "a" 0 int) (field "b" 4 int))' "$tmp/inferred0.layout.ir" ||
  { echo "FAIL inferred.cpp: no borrow-layout record for Pair"; exit 1; }
sed '/^  init_pair(&s, 2);$/d' tests/pathb-borrow/contracts/inferred.cpp > "$tmp/uninit.cpp"
NFCXX_PATHB_BORROW=1 scripts/pathb-dump.rb --ir "$tmp/uninit.cpp" > "$tmp/uninit0.layout.ir" 2>/dev/null
for options in --infer-summaries "--infer-summaries --infer-loan-ends"; do
  scripts/mrb.rb scripts/pathb-borrowck.rb $options "$tmp/inferred0.layout.ir" > "$tmp/out"
  grep -Fq 'ok: local lifetime checks passed' "$tmp/out" || { echo "FAIL inferred.cpp ($options)"; cat "$tmp/out"; exit 1; }
  rc=0
  scripts/mrb.rb scripts/pathb-borrowck.rb $options "$tmp/uninit0.layout.ir" > "$tmp/out" 2>&1 || rc=$?
  if [ "$rc" != 1 ] || ! grep -Fq 'main: uninitialized: s' "$tmp/out"; then
    echo "FAIL inferred.cpp without init_pair ($options): expected exit 1, got $rc"
    cat "$tmp/out"
    exit 1
  fi
done
# Printed summaries are ordinary contracts: pasted back, they check without inference.
{ head -1 "$tmp/inferred0.layout.ir"
  scripts/mrb.rb scripts/pathb-borrowck.rb --infer-summaries "$tmp/inferred0.layout.ir" | sed -n 's/^inferred: //p'
  tail -n +2 "$tmp/inferred0.layout.ir"; } > "$tmp/pasted.ir"
scripts/mrb.rb scripts/pathb-borrowck.rb "$tmp/pasted.ir" > "$tmp/out"
scripts/mrb.rb tests/mruby/oracle/pathb-qbe-emit.rb --no-prune "$tmp/pasted.ir" > "$tmp/pasted-oracle.qbe"
scripts/mrb.rb scripts/pathb-qbe-emit.rb --no-prune "$tmp/pasted.ir" > "$tmp/pasted.qbe"
cmp "$tmp/pasted.qbe" "$tmp/pasted-oracle.qbe"
scripts/mrb.rb scripts/pathb-qbe-emit.rb --no-prune "$tmp/inferred0.layout.ir" > "$tmp/inferred.qbe"
cmp "$tmp/inferred.qbe" "$tmp/pasted.qbe"
"$codegen" "$tmp/inferred.qbe" -o "$tmp/inferred.s"
cc "$tmp/inferred.s" -o "$tmp/inferred"
"$tmp/inferred" || { echo "FAIL inferred.cpp runtime: expected 0"; exit 1; }
echo "ok   inferred summaries for lowered C++ callees, mutant, and native execution"
pass=$((pass + 1))
# Plain calls to inferred returned-alias callees get implicit loans. Holding the
# returned alias across a direct write to its source must be a loan conflict.
aliases=tests/pathb-borrow/contracts/aliases.cpp
sed 's/^  bump(second(&s));$/  int *b = second(\&s); s.b = 9; bump(b);/' "$aliases" > "$tmp/aliases_held.cpp"
for name in aliases aliases_held; do
  src=$aliases
  [ "$name" = aliases ] || src=$tmp/$name.cpp
  NFCXX_PATHB_BORROW=1 scripts/pathb-dump.rb --ir "$src" > "$tmp/$name.ir"
done
scripts/mrb.rb scripts/pathb-borrowck.rb --infer-summaries --infer-loan-ends "$tmp/aliases.ir" > "$tmp/out"
grep -Fq 'ok: local lifetime checks passed' "$tmp/out" || { echo "FAIL $aliases"; cat "$tmp/out"; exit 1; }
rc=0
scripts/mrb.rb scripts/pathb-borrowck.rb --infer-summaries --infer-loan-ends "$tmp/aliases_held.ir" > "$tmp/out" 2>&1 || rc=$?
if [ "$rc" != 1 ] || ! grep -q 'main: loan-conflict: s\[4\.\.8\] (&.*second.*#1)' "$tmp/out"; then
  echo "FAIL $aliases holding the alias across a write: expected exit 1, got $rc"
  cat "$tmp/out"
  exit 1
fi
rc=0
scripts/mrb.rb scripts/pathb-borrowck.rb --infer-summaries "$tmp/aliases.ir" > "$tmp/out" 2>&1 || rc=$?
[ "$rc" = 3 ] || { echo "FAIL $aliases: implicit loans need inference, got $rc"; cat "$tmp/out"; exit 1; }
scripts/mrb.rb scripts/pathb-qbe-emit.rb --no-prune "$tmp/aliases.ir" > "$tmp/aliases.qbe"
"$codegen" "$tmp/aliases.qbe" -o "$tmp/aliases.s"
cc "$tmp/aliases.s" -o "$tmp/aliases"
"$tmp/aliases" || { echo "FAIL $aliases runtime: expected 0"; exit 1; }
echo "ok   implicit returned loans for lowered C++ calls, held-alias mutant, and native execution"
pass=$((pass + 1))
# A result that may point into either of two arguments, or two fields of one, gets a summary with two
# sources and an implicit loan of each. A write to either source while the result is held is a conflict.
two=tests/pathb-borrow/contracts/two_sources.cpp
sed 's/^  bump(pick(&x, &y, 1));$/  int *p = pick(\&x, \&y, 1); y = 9; bump(p);/' "$two" > "$tmp/two_held_arg.cpp"
sed 's/^  bump(either(&s, 0));$/  int *q = either(\&s, 0); s.b = 9; bump(q);/' "$two" > "$tmp/two_held_field.cpp"
for name in two_sources two_held_arg two_held_field; do
  src=$two
  [ "$name" = two_sources ] || src=$tmp/$name.cpp
  NFCXX_PATHB_BORROW=1 scripts/pathb-dump.rb --ir "$src" > "$tmp/$name.ir"
done
scripts/mrb.rb scripts/pathb-borrowck.rb --infer-summaries --infer-loan-ends "$tmp/two_sources.ir" > "$tmp/out"
grep -Fq 'ok: local lifetime checks passed' "$tmp/out" || { echo "FAIL $two"; cat "$tmp/out"; exit 1; }
grep -q '(from-arg 0 0 exclusive) (from-arg 1 0 exclusive)' "$tmp/out" || { echo "FAIL $two: two-argument summary"; cat "$tmp/out"; exit 1; }
grep -q '(from-arg 0 0 exclusive) (from-arg 0 4 exclusive)' "$tmp/out" || { echo "FAIL $two: two-field summary"; cat "$tmp/out"; exit 1; }
for mutant in 'two_held_arg:main: loan-conflict: y (&.*pick.*#1\.2)' 'two_held_field:main: loan-conflict: s\[4\.\.8\] (&.*either.*#2\.2)'; do
  name=${mutant%%:*}
  rc=0
  scripts/mrb.rb scripts/pathb-borrowck.rb --infer-summaries --infer-loan-ends "$tmp/$name.ir" > "$tmp/out" 2>&1 || rc=$?
  if [ "$rc" != 1 ] || ! grep -q "${mutant#*:}" "$tmp/out"; then
    echo "FAIL $two ($name): expected exit 1, got $rc"
    cat "$tmp/out"
    exit 1
  fi
done
{ head -1 "$tmp/two_sources.ir"
  scripts/mrb.rb scripts/pathb-borrowck.rb --infer-summaries --infer-loan-ends "$tmp/two_sources.ir" | sed -n 's/^inferred: //p'
  tail -n +2 "$tmp/two_sources.ir"; } > "$tmp/two_pasted.ir"
scripts/mrb.rb scripts/pathb-borrowck.rb --infer-loan-ends "$tmp/two_pasted.ir" > "$tmp/out"
scripts/mrb.rb tests/mruby/oracle/pathb-qbe-emit.rb --no-prune "$tmp/two_pasted.ir" > "$tmp/two_pasted-oracle.qbe"
scripts/mrb.rb scripts/pathb-qbe-emit.rb --no-prune "$tmp/two_pasted.ir" > "$tmp/two_pasted.qbe"
cmp "$tmp/two_pasted.qbe" "$tmp/two_pasted-oracle.qbe"
scripts/mrb.rb scripts/pathb-qbe-emit.rb --no-prune "$tmp/two_sources.ir" > "$tmp/two_sources.qbe"
cmp "$tmp/two_sources.qbe" "$tmp/two_pasted.qbe"
"$codegen" "$tmp/two_sources.qbe" -o "$tmp/two_sources.s"
cc "$tmp/two_sources.s" -o "$tmp/two_sources"
"$tmp/two_sources" || { echo "FAIL $two runtime: expected 0"; exit 1; }
echo "ok   two-source returned aliases for lowered C++ calls, held-source mutants, emitter validation, and native execution"
pass=$((pass + 1))
# The frontend's (borrow-layout ...) records let a reader of a padded struct be
# summarized and checked. Without them the summary is not found, and the records
# never change generated code. Structs a record cannot describe get none.
lay=tests/pathb-borrow/contracts/layouts.cpp
NFCXX_PATHB_BORROW=1 scripts/pathb-dump.rb --ir "$lay" > "$tmp/lay.ir"
grep -v '^(borrow-layout ' "$tmp/lay.ir" > "$tmp/lay_bare.ir"
cmp -s "$tmp/lay.ir" "$tmp/lay_bare.ir" && { echo "FAIL $lay: no borrow-layout records"; exit 1; }
scripts/mrb.rb scripts/pathb-borrowck.rb --infer-summaries "$tmp/lay.ir" > "$tmp/out"
grep -Fq 'ok: local lifetime checks passed' "$tmp/out" || { echo "FAIL $lay"; cat "$tmp/out"; exit 1; }
rc=0
scripts/mrb.rb scripts/pathb-borrowck.rb --infer-summaries "$tmp/lay_bare.ir" > "$tmp/out" 2>&1 || rc=$?
[ "$rc" = 3 ] || { echo "FAIL $lay without records: expected exit 3, got $rc"; cat "$tmp/out"; exit 1; }
scripts/mrb.rb scripts/pathb-qbe-emit.rb --no-prune "$tmp/lay.ir" > "$tmp/lay.qbe"
scripts/mrb.rb scripts/pathb-qbe-emit.rb --no-prune "$tmp/lay_bare.ir" > "$tmp/lay_bare.qbe"
cmp "$tmp/lay.qbe" "$tmp/lay_bare.qbe"
scripts/mrb.rb tests/mruby/oracle/pathb-qbe-emit.rb --no-prune "$tmp/lay.ir" > "$tmp/lay-oracle.qbe"
cmp "$tmp/lay.qbe" "$tmp/lay-oracle.qbe"
"$codegen" "$tmp/lay.qbe" -o "$tmp/lay.s"
cc "$tmp/lay.s" -o "$tmp/lay"
"$tmp/lay" || { echo "FAIL $lay runtime: expected 0"; exit 1; }
NFCXX_PATHB_BORROW=1 scripts/pathb-dump.rb --ir tests/pathb-borrow/contracts/nolayouts.cpp > "$tmp/nolay.ir"
grep '^(borrow-layout ' "$tmp/nolay.ir" > "$tmp/nolay.layouts" || true
printf '%s\n' '(borrow-layout (struct "Base") 4 4 (field "x" 0 int))' \
  '(borrow-layout (struct "Der") 8 4 (field "<base0>" 0 (struct "Base")) (field "y" 4 int))' \
  '(borrow-layout (struct "Bits") 8 4 (field "a" 0 (bits 0 3)) (field "b" 4 int))' \
  '(borrow-layout (struct "HasU") 4 4 (field "u" 0 (union-of 4 4 int float)))' \
  '(borrow-layout (struct "Ld") 16 16 (field "x" 0 (array 16 unsigned_char)))' \
  '(borrow-layout (struct "Plain") 16 8 (field "z" 0 int) (field "next" 8 (ptr (const (struct "Plain")))))' |
  cmp - "$tmp/nolay.layouts" || { echo "FAIL nolayouts.cpp records"; cat "$tmp/nolay.layouts"; exit 1; }
scripts/mrb.rb scripts/pathb-qbe-emit.rb --no-prune "$tmp/nolay.ir" > "$tmp/nolay.qbe"
# The emitter and its oracle validate the <baseN>, (union-of ...) and (bits ...) records alike.
scripts/mrb.rb tests/mruby/oracle/pathb-qbe-emit.rb --no-prune "$tmp/nolay.ir" > "$tmp/nolay-oracle.qbe"
cmp "$tmp/nolay.qbe" "$tmp/nolay-oracle.qbe" || { echo "FAIL nolayouts.cpp: emitter and oracle differ"; exit 1; }
echo "ok   frontend borrow-layout records, record-less mutant, unsupported structs, and native execution"
pass=$((pass + 1))
# A const pointer result gets a shared alias summary; writing its source while the
# result is live conflicts. The printed summary validates in the emitter and oracle.
calias=tests/pathb-borrow/contracts/const_alias.cpp
sed 's/^  int v = \*q;$/  s.b = 5; int v = *q;/' "$calias" > "$tmp/calias_held.cpp"
NFCXX_PATHB_BORROW=1 scripts/pathb-dump.rb --ir "$calias" > "$tmp/calias.ir"
NFCXX_PATHB_BORROW=1 scripts/pathb-dump.rb --ir "$tmp/calias_held.cpp" > "$tmp/calias_held.ir"
scripts/mrb.rb scripts/pathb-borrowck.rb --infer-summaries --infer-loan-ends "$tmp/calias.ir" > "$tmp/out"
grep -Fq '(returns (ptr (const int)) (from-arg 0 4 shared))' "$tmp/out" && grep -Fq 'ok: local lifetime checks passed' "$tmp/out" ||
  { echo "FAIL $calias"; cat "$tmp/out"; exit 1; }
rc=0
scripts/mrb.rb scripts/pathb-borrowck.rb --infer-summaries --infer-loan-ends "$tmp/calias_held.ir" > "$tmp/out" 2>&1 || rc=$?
if [ "$rc" != 1 ] || ! grep -q 'main: loan-conflict: s\[4\.\.8\] (&.*second.*#1)' "$tmp/out"; then
  echo "FAIL $calias writing the source while the result is live: expected exit 1, got $rc"; cat "$tmp/out"; exit 1
fi
{ head -1 "$tmp/calias.ir"; sed -n 's/^inferred: //p' "$tmp/out"; tail -n +2 "$tmp/calias.ir"; } > "$tmp/calias_pasted.ir"
scripts/mrb.rb scripts/pathb-qbe-emit.rb --no-prune "$tmp/calias_pasted.ir" > "$tmp/calias.qbe"
scripts/mrb.rb tests/mruby/oracle/pathb-qbe-emit.rb --no-prune "$tmp/calias_pasted.ir" > "$tmp/calias-oracle.qbe"
cmp "$tmp/calias.qbe" "$tmp/calias-oracle.qbe"
"$codegen" "$tmp/calias.qbe" -o "$tmp/calias.s"
cc "$tmp/calias.s" -o "$tmp/calias"
"$tmp/calias" || { echo "FAIL $calias runtime: expected 0"; exit 1; }
echo "ok   const pointer results: shared alias summary, held-result mutant, emitter validation, and native execution"
pass=$((pass + 1))
# A local with a destructor is bracketed by exception-stack frame pushes and pops (a frames harness), or has a
# landing pad (exception tables, the default: docs/notes/pathb-zero-cost-eh.md);
# the checker tracks the stack and infers the destructors' summaries. Using the
# object through a pointer after its scope is still found.
raii=tests/pathb-borrow/contracts/raii.cpp
sed 's/^  return r - 3;$/  return get(k) - 3;/' "$raii" > "$tmp/raii_late.cpp"
NFCXX_PATHB_BORROW=1 scripts/pathb-dump.rb --ir "$raii" > "$tmp/raii.ir"
NFCXX_PATHB_BORROW=1 scripts/pathb-dump.rb --ir "$tmp/raii_late.cpp" > "$tmp/raii_late.ir" 2>/dev/null
grep -Fq '@"__curr_eh_stack_entry" $"' "$tmp/raii.ir" || grep -Fq '(eh-pad ' "$tmp/raii.ir" ||
  { echo "FAIL $raii: no exception-stack frame and no landing pad"; exit 1; }
scripts/mrb.rb scripts/pathb-borrowck.rb --infer-summaries --infer-loan-ends "$tmp/raii.ir" > "$tmp/out"
grep -Fq 'ok: local lifetime checks passed' "$tmp/out" || { echo "FAIL $raii"; cat "$tmp/out"; exit 1; }
rc=0
scripts/mrb.rb scripts/pathb-borrowck.rb --infer-summaries --infer-loan-ends "$tmp/raii_late.ir" > "$tmp/out" 2>&1 || rc=$?
if [ "$rc" != 1 ] || ! grep -Fq 'main: use-after-scope: g' "$tmp/out"; then
  echo "FAIL $raii using the object after its scope: expected exit 1, got $rc"; cat "$tmp/out"; exit 1
fi
scripts/mrb.rb scripts/pathb-qbe-emit.rb "$tmp/raii.ir" > "$tmp/raii.qbe"
"$codegen" "$tmp/raii.qbe" -o "$tmp/raii.s"
# EDG's EH runtime (libC.a) defines the exception-stack globals, linked as tests/pathb-qbe/run.sh does.
edglib=${EDG_LIB:-build/edg/lib}
if [ -f "$edglib/libC.a" ]; then
  cc "$tmp/raii.s" -o "$tmp/raii" "$(scripts/pathb-ldrt.rb)" -L"$edglib" -lC -lstdc++ -lgcc_s -lpthread -lm -latomic
  "$tmp/raii" || { echo "FAIL $raii runtime: expected 0"; exit 1; }
else
  echo "skip $raii native run: no $edglib/libC.a"
fi
echo "ok   exception-stack frames around a destructor, after-scope mutant, and native execution"
pass=$((pass + 1))
# C++ destructors: the frontend gives each object a destructor call ends a (drop-obligation ID object PLACE). Each
# tests/pathb-borrow/destructors/*.cpp is checked with inferred summaries and loan ends; its // EXIT: and // OUT: lines
# give the exit status and the output without the inferred summaries. The IR must stay emit-able.
# The // OUT: lines name the slots as a harness with exception tables (the default) does: a PATHB_EH=frames harness
# (docs/notes/pathb-zero-cost-eh.md) numbers its temporaries differently (tmp.2 for tmp), so with one the suffix is
# dropped on both sides.
dtor_cpfe=${PATHB_CPFE:-build/pathb/cmake/bin/cpfe}
dtor_norm=cat; [ -f "$(dirname "$dtor_cpfe")/eh-tables" ] || dtor_norm="sed -E s/\b(tmp)\.[0-9]+\b/\1/g"
for src in tests/pathb-borrow/destructors/*.cpp; do
  mine || continue
  NFCXX_PATHB_BORROW=1 scripts/pathb-dump.rb --ir "$src" > "$tmp/dtor.ir" 2>/dev/null
  grep -Fq '(drop-obligation ' "$tmp/dtor.ir" || { echo "FAIL $src: no drop obligation"; exit 1; }
  rc=0
  scripts/mrb.rb scripts/pathb-borrowck.rb --infer-summaries --infer-loan-ends "$tmp/dtor.ir" > "$tmp/out" 2>&1 || rc=$?
  want=$(sed -n 's,^// EXIT: ,,p' "$src")
  if [ "$rc" != "$want" ] || ! diff -u <(sed -n 's,^// OUT: ,,p' "$src" | $dtor_norm) <(grep -v '^inferred: ' "$tmp/out" | $dtor_norm); then
    echo "FAIL $src: expected exit $want, got $rc"; cat "$tmp/out"; exit 1
  fi
  scripts/mrb.rb scripts/pathb-qbe-emit.rb --no-prune "$tmp/dtor.ir" > "$tmp/dtor.qbe"
  echo "ok   $src"
  pass=$((pass + 1))
done
# A conditional temporary's guard flag (conditional_temporary.cpp): the destruction under the flag's test is accepted
# while the flag is 1 on just the paths that made the object, also when it is set before the object is made (EDG does
# so for &&). Setting it in the arm that makes no object, or to 1 before the expression, or testing the condition
# instead of the flag, is refused.
NFCXX_PATHB_BORROW=1 scripts/pathb-dump.rb --ir tests/pathb-borrow/destructors/conditional_temporary.cpp > "$tmp/cond.ir" 2>/dev/null
grep -Fq '(store int $"tmp" (const int 1))' "$tmp/cond.ir" && grep -Eq '^    \(if %5$' "$tmp/cond.ir" ||
  { echo "FAIL conditional_temporary.cpp: guard flag pattern changed"; exit 1; }
perl -0pe 's/\(store int \$"tmp" \(const int 1\)\)\n\s*//; s/\(set %2 \(const int 0\)\)\)\)/(set %2 (const int 0)) (store int \$"tmp" (const int 1))))/' "$tmp/cond.ir" > "$tmp/cond_else.ir"
perl -0pe 's/\(drop-live "tmp.1"\)\n(\s*)(\(eval \(call void &"_ZN1SC1Ei" \$"tmp.1" \(const int 1\)\)\)\n\s*)\(store int \$"tmp" \(const int 1\)\)/(store int \$"tmp" (const int 1))\n$1(drop-live "tmp.1")\n$1$2/' "$tmp/cond.ir" > "$tmp/cond_early.ir"
sed 's/(store int \$"tmp" (const int 0))/(store int $"tmp" (const int 1))/' "$tmp/cond.ir" > "$tmp/cond_always.ir"
sed 's/^    (if %5$/    (if %1/' "$tmp/cond.ir" > "$tmp/cond_test.ir"
for name in cond_early cond_else cond_always cond_test; do
  cmp -s "$tmp/cond.ir" "$tmp/$name.ir" && { echo "FAIL conditional_temporary.cpp $name: mutation not applied"; exit 1; }
  rc=0
  scripts/mrb.rb scripts/pathb-borrowck.rb --infer-summaries --infer-loan-ends "$tmp/$name.ir" > "$tmp/out" 2>&1 || rc=$?
  if [ "$name" = cond_early ]; then
    want=0; line='ok: local lifetime checks passed (supported subset only)'
  else
    want=3; line='refused: destructor of a C++ object not registered on every path'
  fi
  [ "$rc" = "$want" ] && grep -Fxq "$line" "$tmp/out" ||
    { echo "FAIL conditional_temporary.cpp $name: expected exit $want, got $rc"; cat "$tmp/out"; exit 1; }
  echo "ok   conditional_temporary.cpp $name"
  pass=$((pass + 1))
done
# A zero-filled conditional temporary (conditional_zero_temporary.cpp) is registered in the arm that makes it. The checker
# still reports a real missing drop on it: the destructor under the flag removed, or the object registered at the zero-fill
# before the expression (as the lowering once did), so that the arm that makes none leaves it live.
NFCXX_PATHB_BORROW=1 scripts/pathb-dump.rb --ir tests/pathb-borrow/destructors/conditional_zero_temporary.cpp > "$tmp/zero.ir" 2>/dev/null
perl -0pe 's/\n\s*\(eval \(call void &"_ZN1VD1Ev" (\$"tmp(?:\.\d+)?")\)\)\n\s*\(drop-state "tmp(?:\.\d+)?"\)\)\)\)\)/))))/' "$tmp/zero.ir" > "$tmp/zero_nodrop.ir"
perl -0pe 's/\n(\s*)\(drop-live "(tmp(?:\.\d+)?)"\)(\n\s*\(let %\d+ \(ptr \(const \(struct "V"\)\)\) \(bitcast)/$3/; s/\n(\s*)\(store \(ptr long\) \$("tmp(?:\.\d+)?") \(null/\n$1(drop-live $2)\n$1(store (ptr long) \$$2 (null/' "$tmp/zero.ir" > "$tmp/zero_early.ir"
for name in zero_nodrop zero_early; do
  cmp -s "$tmp/zero.ir" "$tmp/$name.ir" && { echo "FAIL conditional_zero_temporary.cpp $name: mutation not applied"; exit 1; }
  rc=0
  scripts/mrb.rb scripts/pathb-borrowck.rb --infer-summaries --infer-loan-ends "$tmp/$name.ir" > "$tmp/out" 2>&1 || rc=$?
  [ "$rc" = 1 ] && grep -Eq ': missing-drop: tmp' "$tmp/out" ||
    { echo "FAIL conditional_zero_temporary.cpp $name: expected a missing-drop, got exit $rc"; cat "$tmp/out"; exit 1; }
  echo "ok   conditional_zero_temporary.cpp $name"
  pass=$((pass + 1))
done
# Without the drop facts the dangling temporary goes unnoticed (its storage lasts for the whole function), and the QBE
# is the same. The accepted program runs natively.
NFCXX_PATHB_BORROW=1 scripts/pathb-dump.rb --ir tests/pathb-borrow/destructors/temporary_dangling.cpp > "$tmp/dtor.ir"
perl -0pe 's/\s*\((drop-obligation|drop-live|drop-state) [^()\n]*\)//g' "$tmp/dtor.ir" > "$tmp/nodrop.ir"
scripts/mrb.rb scripts/pathb-borrowck.rb --infer-summaries --infer-loan-ends "$tmp/nodrop.ir" > "$tmp/out"
grep -Fq 'ok: local lifetime checks passed' "$tmp/out" || { echo "FAIL temporary_dangling.cpp without drop facts"; cat "$tmp/out"; exit 1; }
scripts/mrb.rb scripts/pathb-qbe-emit.rb --no-prune "$tmp/dtor.ir" > "$tmp/dtor.qbe"
scripts/mrb.rb scripts/pathb-qbe-emit.rb --no-prune "$tmp/nodrop.ir" > "$tmp/nodrop.qbe"
cmp -s "$tmp/dtor.qbe" "$tmp/nodrop.qbe" || { echo "FAIL drop facts change the QBE"; exit 1; }
NFCXX_PATHB_BORROW=1 scripts/pathb-dump.rb --ir tests/pathb-borrow/destructors/raii_ok.cpp > "$tmp/dtor.ir"
scripts/mrb.rb scripts/pathb-qbe-emit.rb "$tmp/dtor.ir" > "$tmp/dtor.qbe"
"$codegen" "$tmp/dtor.qbe" -o "$tmp/dtor.s"
if [ -f "$edglib/libC.a" ]; then
  cc "$tmp/dtor.s" -o "$tmp/dtor" "$(scripts/pathb-ldrt.rb)" -L"$edglib" -lC -lstdc++ -lgcc_s -lpthread -lm -latomic
  "$tmp/dtor" || { echo "FAIL raii_ok.cpp runtime: expected 0"; exit 1; }
else
  echo "skip raii_ok.cpp native run: no $edglib/libC.a"
fi
echo "ok   destructor facts: unnoticed without them, unchanged QBE, and native execution"
pass=$((pass + 1))
# Runtime helpers for long double and __int128 are described by the trusted
# scripts/pathb-runtime.effects; without it their calls are refused. An
# uninitialized operand is found at the helper call. Every summary in the file
# validates in the emitter and oracle too.
ldsrc=tests/pathb-borrow/contracts/longdouble.cpp
effects=scripts/pathb-runtime.effects
sed 's/^  long double a = 2.0L, b = 3.0L;$/  long double a, b = 3.0L;/' "$ldsrc" > "$tmp/ld_uninit.cpp"
NFCXX_PATHB_BORROW=1 scripts/pathb-dump.rb --ir "$ldsrc" > "$tmp/ld.ir"
NFCXX_PATHB_BORROW=1 scripts/pathb-dump.rb --ir "$tmp/ld_uninit.cpp" > "$tmp/ld_uninit.ir" 2>/dev/null
rc=0
scripts/mrb.rb scripts/pathb-borrowck.rb "$tmp/ld.ir" > "$tmp/out" 2>&1 || rc=$?
[ "$rc" = 3 ] || { echo "FAIL $ldsrc without --effects: expected exit 3, got $rc"; cat "$tmp/out"; exit 1; }
scripts/mrb.rb scripts/pathb-borrowck.rb --effects "$effects" "$tmp/ld.ir" > "$tmp/out"
grep -Fq 'ok: local lifetime checks passed' "$tmp/out" || { echo "FAIL $ldsrc"; cat "$tmp/out"; exit 1; }
rc=0
scripts/mrb.rb scripts/pathb-borrowck.rb --effects "$effects" "$tmp/ld_uninit.ir" > "$tmp/out" 2>&1 || rc=$?
if [ "$rc" != 1 ] || ! grep -q '^main: uninitialized: ' "$tmp/out"; then
  echo "FAIL $ldsrc with an uninitialized operand: expected exit 1, got $rc"; cat "$tmp/out"; exit 1
fi
# The module's own summary of a name wins over the file's.
{ head -1 "$tmp/ld.ir"
  echo '(call-effects "__nfcxx_ld_mul" (returns void) (nothrow) (noescape) (closed) (args (write (array 16 unsigned_char)) (read (array 16 unsigned_char)) (read (array 16 unsigned_char))))'
  tail -n +2 "$tmp/ld.ir"; } > "$tmp/ld_own.ir"
rc=0
scripts/mrb.rb scripts/pathb-borrowck.rb --effects "$effects" "$tmp/ld_own.ir" > "$tmp/out" 2>&1 || rc=$?
if [ "$rc" != 1 ] || ! grep -q '^main: uninitialized: ' "$tmp/out"; then
  echo "FAIL $ldsrc: a module summary must override --effects (write needs its output initialized), got $rc"; cat "$tmp/out"; exit 1
fi
echo '(borrow-layout (struct "X") 4 4)' > "$tmp/bad.effects"
rc=0
scripts/mrb.rb scripts/pathb-borrowck.rb --effects "$tmp/bad.effects" "$tmp/ld.ir" > "$tmp/out" 2>&1 || rc=$?
[ "$rc" = 2 ] || { echo "FAIL --effects with a non-call-effects form: expected exit 2, got $rc"; exit 1; }
{ head -1 "$tmp/ld.ir"; grep -v '^;' "$effects"; tail -n +2 "$tmp/ld.ir"; } > "$tmp/ld_effects.ir"
scripts/mrb.rb scripts/pathb-qbe-emit.rb --no-prune "$tmp/ld_effects.ir" > "$tmp/ld.qbe"
scripts/mrb.rb tests/mruby/oracle/pathb-qbe-emit.rb --no-prune "$tmp/ld_effects.ir" > "$tmp/ld-oracle.qbe"
cmp "$tmp/ld.qbe" "$tmp/ld-oracle.qbe"
scripts/mrb.rb scripts/pathb-qbe-emit.rb --no-prune "$tmp/ld.ir" | cmp - "$tmp/ld.qbe"
ldrt=$(scripts/pathb-ldrt.rb)
"$codegen" "$tmp/ld.qbe" -o "$tmp/ld.s"
cc "$tmp/ld.s" "$ldrt" -lstdc++ -lm -o "$tmp/ld"
"$tmp/ld" || { echo "FAIL $ldsrc runtime: expected 0"; exit 1; }
echo "ok   runtime helper effects, uninitialized operand, module precedence, emitter validation, and native execution"
pass=$((pass + 1))
# A struct passed by value gets a (byval T) summary: the caller's copy must be
# initialized, and the callee checks its own copy. The pasted summary validates
# in the emitter and oracle.
bvsrc=tests/pathb-borrow/contracts/byval.cpp
sed 's/ v.d = 3;//' "$bvsrc" > "$tmp/byval_uninit.cpp"
NFCXX_PATHB_BORROW=1 scripts/pathb-dump.rb --ir "$bvsrc" > "$tmp/byval.ir"
NFCXX_PATHB_BORROW=1 scripts/pathb-dump.rb --ir "$tmp/byval_uninit.cpp" > "$tmp/byval_uninit.ir" 2>/dev/null
scripts/mrb.rb scripts/pathb-borrowck.rb --infer-summaries --infer-loan-ends "$tmp/byval.ir" > "$tmp/out"
grep -Fq '(args (byval (struct "V"))))' "$tmp/out" && grep -Fq 'ok: local lifetime checks passed' "$tmp/out" ||
  { echo "FAIL $bvsrc"; cat "$tmp/out"; exit 1; }
{ head -1 "$tmp/byval.ir"; sed -n 's/^inferred: //p' "$tmp/out"; tail -n +2 "$tmp/byval.ir"; } > "$tmp/byval_pasted.ir"
scripts/mrb.rb scripts/pathb-borrowck.rb "$tmp/byval_pasted.ir" | grep -Fq 'ok: local lifetime checks passed' ||
  { echo "FAIL $bvsrc with the pasted summary"; exit 1; }
rc=0
scripts/mrb.rb scripts/pathb-borrowck.rb --infer-summaries --infer-loan-ends "$tmp/byval_uninit.ir" > "$tmp/out" 2>&1 || rc=$?
if [ "$rc" != 1 ] || ! grep -Fq 'main: uninitialized: tmp' "$tmp/out"; then
  echo "FAIL $bvsrc passing an uninitialized field: expected exit 1, got $rc"; cat "$tmp/out"; exit 1
fi
scripts/mrb.rb scripts/pathb-qbe-emit.rb --no-prune "$tmp/byval_pasted.ir" > "$tmp/byval.qbe"
scripts/mrb.rb tests/mruby/oracle/pathb-qbe-emit.rb --no-prune "$tmp/byval_pasted.ir" > "$tmp/byval-oracle.qbe"
cmp "$tmp/byval.qbe" "$tmp/byval-oracle.qbe"
"$codegen" "$tmp/byval.qbe" -o "$tmp/byval.s"
cc "$tmp/byval.s" -o "$tmp/byval"
"$tmp/byval" || { echo "FAIL $bvsrc runtime: expected 0"; exit 1; }
echo "ok   by-value aggregate arguments: inferred byval summary, uninitialized field, emitter validation, and native execution"
pass=$((pass + 1))
# A call of a may-throw callee is checked on its normal path, and the exceptional edge leaves the function (the
# runtime runs the destructors of its frames and every local dies). A destructor frame does not block the call,
# and the callers are inferred as may-throw. The emitter and oracle accept the summaries.
thr=tests/pathb-borrow/contracts/throws.cpp
threff=tests/pathb-borrow/throws/may.effects
NFCXX_PATHB_BORROW=1 scripts/pathb-dump.rb --ir "$thr" > "$tmp/thr.ir"
scripts/mrb.rb scripts/pathb-borrowck.rb --infer-summaries --infer-loan-ends --effects "$threff" "$tmp/thr.ir" > "$tmp/out"
grep -Fq '(call-effects "_Z6calleei" (returns int) (may-throw)' "$tmp/out" &&
  grep -Fq '(call-effects "_Z10with_locali" (returns int) (may-throw)' "$tmp/out" &&
  grep -Fq 'ok: local lifetime checks passed' "$tmp/out" || { echo "FAIL $thr"; cat "$tmp/out"; exit 1; }
{ head -1 "$tmp/thr.ir"; grep -v "^;" "$threff"; tail -n +2 "$tmp/thr.ir"; } > "$tmp/thr_effects.ir"
scripts/mrb.rb scripts/pathb-qbe-emit.rb --no-prune "$tmp/thr_effects.ir" > "$tmp/thr.qbe"
scripts/mrb.rb tests/mruby/oracle/pathb-qbe-emit.rb --no-prune "$tmp/thr_effects.ir" > "$tmp/thr-oracle.qbe"
cmp "$tmp/thr.qbe" "$tmp/thr-oracle.qbe"
# The mutant adds an uncalled function whose normal path writes an uninitialized local through the may-throw callee.
{ cat "$thr"; printf '%s\n' 'int lone(int c) {' '  int x;' '  may(&x);' '  return x + c;' '}'; } > "$tmp/throws_uninit.cpp"
NFCXX_PATHB_BORROW=1 scripts/pathb-dump.rb --ir "$tmp/throws_uninit.cpp" > "$tmp/thr_uninit.ir" 2>/dev/null
rc=0
scripts/mrb.rb scripts/pathb-borrowck.rb --infer-summaries --infer-loan-ends --effects "$threff" "$tmp/thr_uninit.ir" > "$tmp/out" 2>&1 || rc=$?
if [ "$rc" != 1 ] || ! grep -Fq '_Z4lonei: uninitialized: x' "$tmp/out"; then
  echo "FAIL $thr with an uninitialized local before the throwing call: expected exit 1, got $rc"; cat "$tmp/out"; exit 1
fi
# (loc ...) statements name the place of a diagnostic.
NFCXX_IR_LOC=1 NFCXX_PATHB_BORROW=1 scripts/pathb-dump.rb --ir "$tmp/throws_uninit.cpp" > "$tmp/thr_loc.ir" 2>/dev/null
rc=0
scripts/mrb.rb scripts/pathb-borrowck.rb --infer-summaries --infer-loan-ends --effects "$threff" "$tmp/thr_loc.ir" > "$tmp/out" 2>&1 || rc=$?
grep -Fq "_Z4lonei: uninitialized: x at $tmp/throws_uninit.cpp:" "$tmp/out" || { echo "FAIL source locations in diagnostics (exit $rc)"; cat "$tmp/out"; exit 1; }
echo "ok   calls of may-throw callees, destructor frames around them, uninitialized mutant, source locations, and emitter validation"
pass=$((pass + 1))
# Struct records with array fields, and a long double passed by value through the frontend's pseudo-struct record
# (struct "__nfcxx_ld") with its 10 significant bytes. Each summary inferred from a body validates in the emitter and
# oracle when pasted back, the mutants are found, and the long double program runs natively.
for name in array_fields longdouble_byval; do
  src=tests/pathb-borrow/contracts/$name.cpp
  case $name in
    array_fields) sed '/^  g.rows\[1\].tag = 1; g.rows\[1\].v\[0\] = 2; g.rows\[1\].v\[1\] = 3;$/d' "$src" > "$tmp/$name.mut.cpp" ; mut_want='main: uninitialized: g' ;;
    longdouble_byval) sed 's/^  long double z = 1.5L;$/  long double z;/' "$src" > "$tmp/$name.mut.cpp"; mut_want='main: uninitialized: tmp.2' ;;
  esac
  NFCXX_PATHB_BORROW=1 scripts/pathb-dump.rb --ir "$src" > "$tmp/$name.ir"
  NFCXX_PATHB_BORROW=1 scripts/pathb-dump.rb --ir "$tmp/$name.mut.cpp" > "$tmp/$name.mut.ir" 2>/dev/null
  scripts/mrb.rb scripts/pathb-borrowck.rb --infer-summaries --infer-loan-ends --effects scripts/pathb-runtime.effects "$tmp/$name.ir" > "$tmp/out"
  grep -Fq 'ok: local lifetime checks passed' "$tmp/out" || { echo "FAIL $src"; cat "$tmp/out"; exit 1; }
  rc=0
  scripts/mrb.rb scripts/pathb-borrowck.rb --infer-summaries --infer-loan-ends --effects scripts/pathb-runtime.effects "$tmp/$name.mut.ir" > "$tmp/out" 2>&1 || rc=$?
  if [ "$rc" != 1 ] || ! grep -Fq "$mut_want" "$tmp/out"; then
    echo "FAIL $src mutant: expected exit 1 with '$mut_want', got $rc"; cat "$tmp/out"; exit 1
  fi
  { head -1 "$tmp/$name.ir"; scripts/mrb.rb scripts/pathb-borrowck.rb --infer-summaries --effects scripts/pathb-runtime.effects "$tmp/$name.ir" | sed -n 's/^inferred: //p'; tail -n +2 "$tmp/$name.ir"; } > "$tmp/$name.pasted.ir"
  scripts/mrb.rb scripts/pathb-qbe-emit.rb --no-prune "$tmp/$name.pasted.ir" > "$tmp/$name.qbe"
  scripts/mrb.rb tests/mruby/oracle/pathb-qbe-emit.rb --no-prune "$tmp/$name.pasted.ir" > "$tmp/$name-oracle.qbe"
  cmp "$tmp/$name.qbe" "$tmp/$name-oracle.qbe"
  "$codegen" "$tmp/$name.qbe" -o "$tmp/$name.s"
  cc "$tmp/$name.s" $(scripts/pathb-ldrt.rb) -lstdc++ -lm -o "$tmp/$name"
  "$tmp/$name" || { echo "FAIL $src runtime: expected 0"; exit 1; }
done
echo "ok   array fields in records, long double by value through the (struct \"__nfcxx_ld\") record, mutants, emitter validation, and native execution"
pass=$((pass + 1))
# Scalar C library functions have trusted summaries (scripts/pathb-libc.effects). The program declares the prototypes
# itself, so the module holds nothing else; without the file its calls are refused, and with it the program runs. The
# file's __issignalingl takes a long double, which this module has no record for: that summary is dropped, not an error.
libsrc=tests/pathb-borrow/contracts/libc.cpp
NFCXX_PATHB_BORROW=1 scripts/pathb-dump.rb --ir "$libsrc" > "$tmp/libc.ir"
rc=0
scripts/mrb.rb scripts/pathb-borrowck.rb --infer-summaries --infer-loan-ends "$tmp/libc.ir" > "$tmp/out" 2>&1 || rc=$?
[ "$rc" = 3 ] && grep -Fq 'calls require lifetime/effect contracts' "$tmp/out" || { echo "FAIL $libsrc without the libc summaries: expected exit 3, got $rc"; cat "$tmp/out"; exit 1; }
scripts/mrb.rb scripts/pathb-borrowck.rb --infer-summaries --infer-loan-ends --effects scripts/pathb-libc.effects "$tmp/libc.ir" > "$tmp/out"
grep -Fq 'ok: local lifetime checks passed' "$tmp/out" || { echo "FAIL $libsrc"; cat "$tmp/out"; exit 1; }
scripts/mrb.rb scripts/pathb-qbe-emit.rb --no-prune "$tmp/libc.ir" > "$tmp/libc.qbe"
"$codegen" "$tmp/libc.qbe" -o "$tmp/libc.s"
cc "$tmp/libc.s" -lm -o "$tmp/libc"
"$tmp/libc" || { echo "FAIL $libsrc runtime: expected 0"; exit 1; }
echo "ok   scalar C library summaries (--effects scripts/pathb-libc.effects) and native execution"
pass=$((pass + 1))
# Aggregate results: the caller's buffer (sret) is an init argument, summarized from the callee's body. A missing call
# leaves the buffer uninitialized at its use. __int128 passed and returned by value runs natively over the runtime
# helpers; its pasted summaries validate in the emitter and oracle.
for name in sret int128_return; do
  src=tests/pathb-borrow/contracts/$name.cpp
  NFCXX_PATHB_BORROW=1 scripts/pathb-dump.rb --ir "$src" > "$tmp/$name.ir"
  scripts/mrb.rb scripts/pathb-borrowck.rb --infer-summaries --infer-loan-ends --effects scripts/pathb-runtime.effects "$tmp/$name.ir" > "$tmp/out"
  grep -Fq 'ok: local lifetime checks passed' "$tmp/out" || { echo "FAIL $src"; cat "$tmp/out"; exit 1; }
  { head -1 "$tmp/$name.ir"; scripts/mrb.rb scripts/pathb-borrowck.rb --infer-summaries --effects scripts/pathb-runtime.effects "$tmp/$name.ir" | sed -n 's/^inferred: //p'; tail -n +2 "$tmp/$name.ir"; } > "$tmp/$name.pasted.ir"
  scripts/mrb.rb scripts/pathb-qbe-emit.rb --no-prune "$tmp/$name.pasted.ir" > "$tmp/$name.qbe"
  scripts/mrb.rb tests/mruby/oracle/pathb-qbe-emit.rb --no-prune "$tmp/$name.pasted.ir" > "$tmp/$name-oracle.qbe"
  cmp "$tmp/$name.qbe" "$tmp/$name-oracle.qbe"
  "$codegen" "$tmp/$name.qbe" -o "$tmp/$name.s"
  cc "$tmp/$name.s" $(scripts/pathb-ldrt.rb) -lstdc++ -lm -o "$tmp/$name"
  "$tmp/$name" || { echo "FAIL $src runtime: expected 0"; exit 1; }
done
sed 's/^  P q = make(2);$/  P q;/' tests/pathb-borrow/contracts/sret.cpp > "$tmp/sret_nocall.cpp"
NFCXX_PATHB_BORROW=1 scripts/pathb-dump.rb --ir "$tmp/sret_nocall.cpp" > "$tmp/sret_nocall.ir" 2>/dev/null
rc=0
scripts/mrb.rb scripts/pathb-borrowck.rb --infer-summaries --infer-loan-ends "$tmp/sret_nocall.ir" > "$tmp/out" 2>&1 || rc=$?
if [ "$rc" != 1 ] || ! grep -Fq 'main: uninitialized: q' "$tmp/out"; then
  echo "FAIL sret without the call: expected exit 1, got $rc"; cat "$tmp/out"; exit 1
fi
echo "ok   aggregate results (sret) as init arguments, __int128 by value and by result, mutant, emitter validation, and native execution"
pass=$((pass + 1))
# try/catch: EDG's try block is _setjmp on a frame, and its handler is entered from the throw points of the body,
# with the body's locals destroyed. A typed catch with a catch (...) after it, and a rethrow from an inner handler,
# check and run natively. The errors module has one function per handler-path rule; its two correct cases give no
# diagnostic.
tc=tests/pathb-borrow/contracts/try_catch.cpp
NFCXX_PATHB_BORROW=1 scripts/pathb-dump.rb --ir "$tc" > "$tmp/tc.ir"
scripts/mrb.rb scripts/pathb-borrowck.rb --infer-summaries --infer-loan-ends "$tmp/tc.ir" > "$tmp/out"
grep -Fq 'ok: local lifetime checks passed' "$tmp/out" || { echo "FAIL $tc"; cat "$tmp/out"; exit 1; }
{ head -1 "$tmp/tc.ir"; sed -n 's/^inferred: //p' "$tmp/out"; tail -n +2 "$tmp/tc.ir"; } > "$tmp/tc_pasted.ir"
scripts/mrb.rb scripts/pathb-qbe-emit.rb --no-prune "$tmp/tc_pasted.ir" > "$tmp/tc.qbe"
scripts/mrb.rb tests/mruby/oracle/pathb-qbe-emit.rb --no-prune "$tmp/tc_pasted.ir" > "$tmp/tc-oracle.qbe"
cmp "$tmp/tc.qbe" "$tmp/tc-oracle.qbe"
edglib=${EDG_LIB:-build/edg/lib}
if [ -f "$edglib/libC.a" ]; then
  "$codegen" "$tmp/tc.qbe" -o "$tmp/tc.s"
  cc "$tmp/tc.s" -o "$tmp/tc" "$(scripts/pathb-ldrt.rb)" -L"$edglib" -lC -lstdc++ -lgcc_s -lpthread -lm -latomic
  "$tmp/tc" || { echo "FAIL $tc runtime: expected 0"; exit 1; }
else
  echo "skip $tc native run: no $edglib/libC.a"
fi
tce=tests/pathb-borrow/contracts/try_catch_errors.cpp
NFCXX_PATHB_BORROW=1 scripts/pathb-dump.rb --ir "$tce" > "$tmp/tce.ir"
rc=0
scripts/mrb.rb scripts/pathb-borrowck.rb --infer-loan-ends --effects tests/pathb-borrow/throws/may.effects "$tmp/tce.ir" > "$tmp/out" 2>&1 || rc=$?
printf '%s\n' '_Z9late_initv: uninitialized: x' '_Z13dangling_bodyv: use-after-scope: inner' \
  '_Z12outer_directv: uninitialized: x' '_Z18dangling_exceptionv: use-after-scope: exception object' > "$tmp/tce.expect"
if [ "$rc" != 1 ] || ! diff -u "$tmp/tce.expect" "$tmp/out"; then
  echo "FAIL $tce: expected exit 1 with the handler-path diagnostics, got $rc"; exit 1
fi
# A handler with only typed clauses has no "no clause matched" path (the runtime longjmps only into a matching try):
# tests/cases/exceptions.cpp returns from both its body and its one typed handler, and EDG's dead fall-through after
# them does not pop main's frame.
NFCXX_PATHB_BORROW=1 scripts/pathb-dump.rb --ir tests/cases/exceptions.cpp > "$tmp/exceptions.ir"
scripts/mrb.rb scripts/pathb-borrowck.rb --infer-summaries --infer-loan-ends "$tmp/exceptions.ir" > "$tmp/out"
grep -Fq 'ok: local lifetime checks passed' "$tmp/out" || { echo "FAIL tests/cases/exceptions.cpp"; cat "$tmp/out"; exit 1; }
echo "ok   try/catch handlers from throw points, typed and catch-all clauses, rethrow, handler-path mutants, and native execution"
pass=$((pass + 1))
# A lowered VLA's pointer local has declaration facts. (EDG's exception-stack
# registration around it is still refused, for its own reason.)
NFCXX_PATHB_BORROW=1 scripts/pathb-dump.rb --ir tests/pathb-borrow/contracts/vla.cpp > "$tmp/vla.ir"
grep -Fq '(decl $"a" val)' "$tmp/vla.ir" && grep -Fq '(scope-end $"a")' "$tmp/vla.ir" ||
  { echo "FAIL vla.cpp: no facts for the VLA"; exit 1; }
rc=0
scripts/mrb.rb scripts/pathb-borrowck.rb "$tmp/vla.ir" > "$tmp/out" 2>&1 || rc=$?
if [ "$rc" != 3 ] || grep -Fq 'missing declaration facts' "$tmp/out"; then
  echo "FAIL vla.cpp: expected a refusal other than missing facts, got $rc"; cat "$tmp/out"; exit 1
fi
echo "ok   declaration facts for lowered VLAs"
pass=$((pass + 1))
# Call-argument temporaries get (decl ... temp) facts around their full expression,
# so a recursive callee gets a summary. An uninitialized argument is still found.
temps=tests/pathb-borrow/contracts/temporaries.cpp
NFCXX_PATHB_BORROW=1 scripts/pathb-dump.rb --ir "$temps" > "$tmp/temps.ir"
grep -Fq '(decl $"tmp" temp)' "$tmp/temps.ir" && grep -Fq '(scope-end $"tmp")' "$tmp/temps.ir" ||
  { echo "FAIL $temps: missing temporary facts"; exit 1; }
sed 's/int c = 0;/int c;/' "$temps" > "$tmp/temps_uninit.cpp"
NFCXX_PATHB_BORROW=1 scripts/pathb-dump.rb --ir "$tmp/temps_uninit.cpp" > "$tmp/temps_uninit.ir"
for options in --infer-summaries "--infer-summaries --infer-loan-ends"; do
  scripts/mrb.rb scripts/pathb-borrowck.rb $options "$tmp/temps.ir" > "$tmp/out"
  grep -Fq 'ok: local lifetime checks passed' "$tmp/out" || { echo "FAIL $temps ($options)"; cat "$tmp/out"; exit 1; }
  rc=0
  scripts/mrb.rb scripts/pathb-borrowck.rb $options "$tmp/temps_uninit.ir" > "$tmp/out" 2>&1 || rc=$?
  if [ "$rc" != 1 ] || ! grep -Fq 'main: uninitialized: c' "$tmp/out"; then
    echo "FAIL $temps with an uninitialized argument ($options): expected exit 1, got $rc"
    cat "$tmp/out"
    exit 1
  fi
done
scripts/mrb.rb scripts/pathb-qbe-emit.rb --no-prune "$tmp/temps.ir" > "$tmp/temps.qbe"
"$codegen" "$tmp/temps.qbe" -o "$tmp/temps.s"
cc "$tmp/temps.s" -o "$tmp/temps"
"$tmp/temps" || { echo "FAIL $temps runtime: expected 0"; exit 1; }
echo "ok   temporary facts for lowered C++ call arguments, mutant, and native execution"
pass=$((pass + 1))
# Checking facts and value-transfer policy must not change native execution.
# Loan erasure and replacing explicit transfers with loads must yield the same QBE.
for loan_ir in tests/mruby/pathb-edge/loan_facts.ir tests/mruby/pathb-edge/reborrow_facts.ir tests/mruby/pathb-edge/move_facts.ir tests/mruby/pathb-edge/field_move_facts.ir tests/mruby/pathb-edge/drop_state_facts.ir tests/mruby/pathb-edge/object_drop_facts.ir; do
scripts/mrb.rb scripts/pathb-borrowck.rb "$loan_ir" > "$tmp/loan-check"
scripts/mrb.rb scripts/pathb-borrowck.rb --infer-loan-ends "$loan_ir" > "$tmp/inferred-check"
scripts/mrb.rb scripts/pathb-qbe-emit.rb --no-prune "$loan_ir" > "$tmp/loans.qbe"
scripts/mrb.rb tests/mruby/oracle/pathb-qbe-emit.rb --no-prune "$loan_ir" > "$tmp/oracle.qbe"
cmp "$tmp/loans.qbe" "$tmp/oracle.qbe"
sed -E 's/\((move-value|copy-value) int (\(offset \$"s" [0-9]+\))\)/\(load int \2\)/g; s/\((move-value|copy-value) int (\$"x")\)/\(load int \2\)/g; s/\(reborrow \(ptr int\) "[^"]+" (shared|exclusive) "[^"]+" (%[0-9]+)\)/\2/g; s/\(borrow \(ptr int\) "[^"]+" (shared|exclusive) (\$"x")\)/\2/g; /\(loan-end /d; /\(drop-(obligation|live|state|state-if-live) /d' "$loan_ir" > "$tmp/plain.ir"
scripts/mrb.rb scripts/pathb-qbe-emit.rb --no-prune "$tmp/plain.ir" > "$tmp/plain.qbe"
cmp "$tmp/loans.qbe" "$tmp/plain.qbe"
"$codegen" "$tmp/loans.qbe" -o "$tmp/loans.s"
cc "$tmp/loans.s" -o "$tmp/loans"
rc=0
"$tmp/loans" || rc=$?
[ "$rc" = 7 ] || { echo "FAIL loan runtime: expected 7, got $rc"; exit 1; }
echo "ok   $loan_ir metadata erasure, emitter oracle, and native execution"
pass=$((pass + 1))
done
# Semantic layouts change initialization proof, never generated code. Without
# the contract, the same whole-object borrow must retain conservative padding checks.
semantic_ir=tests/mruby/pathb-edge/semantic_layout_facts.ir
for mode in explicit inferred; do
  options=()
  [ "$mode" = explicit ] || options=(--infer-loan-ends)
  scripts/mrb.rb scripts/pathb-borrowck.rb "${options[@]}" "$semantic_ir" > "$tmp/semantic-check"
done
scripts/mrb.rb scripts/pathb-qbe-emit.rb --no-prune "$semantic_ir" > "$tmp/semantic.qbe"
scripts/mrb.rb tests/mruby/oracle/pathb-qbe-emit.rb --no-prune "$semantic_ir" > "$tmp/semantic-oracle.qbe"
cmp "$tmp/semantic.qbe" "$tmp/semantic-oracle.qbe"
sed '/^(borrow-layout /d' "$semantic_ir" > "$tmp/unannotated.ir"
rc=0
scripts/mrb.rb scripts/pathb-borrowck.rb "$tmp/unannotated.ir" > "$tmp/unannotated-check" 2>&1 || rc=$?
if [ "$rc" != 1 ] || ! grep -Fq 'uninitialized: s' "$tmp/unannotated-check"; then
  echo "FAIL semantic layout fallback: expected conservative padding error, got $rc"
  cat "$tmp/unannotated-check"
  exit 1
fi
scripts/mrb.rb scripts/pathb-qbe-emit.rb --no-prune "$tmp/unannotated.ir" > "$tmp/unannotated.qbe"
cmp "$tmp/semantic.qbe" "$tmp/unannotated.qbe"
"$codegen" "$tmp/semantic.qbe" -o "$tmp/semantic.s"
cc "$tmp/semantic.s" -o "$tmp/semantic"
rc=0
"$tmp/semantic" || rc=$?
[ "$rc" = 7 ] || { echo "FAIL semantic layout runtime: expected 7, got $rc"; exit 1; }
echo "ok   semantic layout padding proof, metadata erasure, oracle, and native execution"
pass=$((pass + 1))
# Contract metadata must not replace or erase actual calls. Link audited C
# helpers and validate their observed scalar results in both checker modes.
call_ir=tests/mruby/pathb-edge/call_effects_facts.ir
for mode in explicit inferred; do
  options=()
  [ "$mode" = explicit ] || options=(--infer-loan-ends)
  scripts/mrb.rb scripts/pathb-borrowck.rb "${options[@]}" "$call_ir" > "$tmp/call-check"
done
scripts/mrb.rb scripts/pathb-qbe-emit.rb --no-prune "$call_ir" > "$tmp/calls.qbe"
scripts/mrb.rb tests/mruby/oracle/pathb-qbe-emit.rb --no-prune "$call_ir" > "$tmp/call-oracle.qbe"
cmp "$tmp/calls.qbe" "$tmp/call-oracle.qbe"
sed '/^(call-effects /d' "$call_ir" > "$tmp/uncontracted.ir"
rc=0
scripts/mrb.rb scripts/pathb-borrowck.rb "$tmp/uncontracted.ir" > "$tmp/uncontracted-check" 2>&1 || rc=$?
if [ "$rc" != 3 ] || ! grep -Fq 'calls require lifetime/effect contracts' "$tmp/uncontracted-check"; then
  echo "FAIL uncontracted call: expected refusal, got $rc"
  cat "$tmp/uncontracted-check"
  exit 1
fi
scripts/mrb.rb scripts/pathb-qbe-emit.rb --no-prune "$tmp/uncontracted.ir" > "$tmp/uncontracted.qbe"
cmp "$tmp/calls.qbe" "$tmp/uncontracted.qbe"
"$codegen" "$tmp/calls.qbe" -o "$tmp/calls.s"
cc "$tmp/calls.s" tests/pathb-borrow/native/call_effects.c -o "$tmp/calls"
rc=0
"$tmp/calls" || rc=$?
[ "$rc" = 7 ] || { echo "FAIL contracted native calls: expected 7, got $rc"; exit 1; }
echo "ok   actual contracted calls, metadata erasure, oracle, and native execution"
pass=$((pass + 1))
# A returned alias is an actual pointer result; loan metadata erases to an
# ordinary call with byte-identical QBE and an observable write through it.
returned_ir=tests/mruby/pathb-edge/returned_loan_facts.ir
for mode in explicit inferred; do
  options=()
  [ "$mode" = explicit ] || options=(--infer-loan-ends)
  scripts/mrb.rb scripts/pathb-borrowck.rb "${options[@]}" "$returned_ir" > "$tmp/returned-check"
done
scripts/mrb.rb scripts/pathb-qbe-emit.rb --no-prune "$returned_ir" > "$tmp/returned.qbe"
scripts/mrb.rb tests/mruby/oracle/pathb-qbe-emit.rb --no-prune "$returned_ir" > "$tmp/returned-oracle.qbe"
cmp "$tmp/returned.qbe" "$tmp/returned-oracle.qbe"
sed -e '/^(call-effects /d' -e 's/(call-borrow (ptr int) "R" root /(call (ptr int) /' "$returned_ir" > "$tmp/returned-plain.ir"
scripts/mrb.rb scripts/pathb-qbe-emit.rb --no-prune "$tmp/returned-plain.ir" > "$tmp/returned-plain.qbe"
cmp "$tmp/returned.qbe" "$tmp/returned-plain.qbe"
"$codegen" "$tmp/returned.qbe" -o "$tmp/returned.s"
cc "$tmp/returned.s" tests/pathb-borrow/native/call_effects.c -o "$tmp/returned"
rc=0
"$tmp/returned" || rc=$?
[ "$rc" = 7 ] || { echo "FAIL returned alias runtime: expected 7, got $rc"; exit 1; }
echo "ok   returned alias calls, metadata erasure, oracle, and native execution"
pass=$((pass + 1))
# Verified callees and their caller in one module run natively.
verified_ir=tests/mruby/pathb-edge/verified_callee_facts.ir
for mode in explicit inferred; do
  options=()
  [ "$mode" = explicit ] || options=(--infer-loan-ends)
  scripts/mrb.rb scripts/pathb-borrowck.rb "${options[@]}" "$verified_ir" > "$tmp/verified-check"
done
scripts/mrb.rb scripts/pathb-qbe-emit.rb --no-prune "$verified_ir" > "$tmp/verified.qbe"
scripts/mrb.rb tests/mruby/oracle/pathb-qbe-emit.rb --no-prune "$verified_ir" > "$tmp/verified-oracle.qbe"
cmp "$tmp/verified.qbe" "$tmp/verified-oracle.qbe"
"$codegen" "$tmp/verified.qbe" -o "$tmp/verified.s"
cc "$tmp/verified.s" -o "$tmp/verified"
rc=0
"$tmp/verified" || rc=$?
[ "$rc" = 7 ] || { echo "FAIL verified callees runtime: expected 7, got $rc"; exit 1; }
echo "ok   verified callee bodies, caller, oracle, and native execution"
pass=$((pass + 1))
# String and counted reads (scripts/pathb-string.effects). The module declares none of these functions, so without the file
# each call is refused. With it the calls check, and a read through an extent the checker does not know is refused when
# it may reach bytes that are not initialized. The emitter and its oracle accept the positive modules alike.
for src in tests/pathb-borrow/strings/*.ir; do
  mine || continue
  rc=0
  scripts/mrb.rb scripts/pathb-borrowck.rb "$src" > "$tmp/out" 2>&1 || rc=$?
  [ "$rc" = 3 ] && grep -Fxq 'refused: calls require lifetime/effect contracts' "$tmp/out" || { echo "FAIL $src without the string summaries: expected refusal, got $rc"; cat "$tmp/out"; exit 1; }
  rc=0
  scripts/mrb.rb scripts/pathb-borrowck.rb --effects scripts/pathb-string.effects "$src" > "$tmp/out" 2>&1 || rc=$?
  want=$(head -1 "${src%.ir}.expect")
  if [ "$rc" != "$want" ] || ! diff -u <(tail -n +2 "${src%.ir}.expect") "$tmp/out"; then
    echo "FAIL $src (--effects scripts/pathb-string.effects): expected exit $want, got $rc"
    cat "$tmp/out"
    exit 1
  fi
  if [ "$want" = 0 ]; then
    scripts/mrb.rb scripts/pathb-qbe-emit.rb --no-prune "$src" > "$tmp/string.qbe"
    scripts/mrb.rb tests/mruby/oracle/pathb-qbe-emit.rb --no-prune "$src" > "$tmp/string-oracle.qbe"
    cmp "$tmp/string.qbe" "$tmp/string-oracle.qbe"
  fi
  echo "ok   $src (--effects scripts/pathb-string.effects)"
  pass=$((pass + 1))
done
# An owned returned source, (owned K KIND), is parsed alike by the checker, the QBE emitter and its oracle.
for src in tests/pathb-borrow/inferred/owned_read.ir tests/pathb-borrow/returned/owned_field.ir; do
  mine || continue
  scripts/mrb.rb scripts/pathb-qbe-emit.rb --no-prune "$src" > "$tmp/owned.qbe"
  scripts/mrb.rb tests/mruby/oracle/pathb-qbe-emit.rb --no-prune "$src" > "$tmp/owned-oracle.qbe"
  cmp "$tmp/owned.qbe" "$tmp/owned-oracle.qbe"
  for emitter in scripts/pathb-qbe-emit.rb tests/mruby/oracle/pathb-qbe-emit.rb; do
    rc=0
    sed 's/(owned 0 shared)/(owned 0)/' "$src" > "$tmp/owned-bad.ir"
    scripts/mrb.rb "$emitter" --no-prune "$tmp/owned-bad.ir" > "$tmp/out" 2>&1 || rc=$?
    [ "$rc" != 0 ] && grep -Fq 'returned alias contract form' "$tmp/out" || { echo "FAIL $emitter accepted a malformed owned source"; cat "$tmp/out"; exit 1; }
  done
  echo "ok   $src (emitter and oracle parse owned sources)"
  pass=$((pass + 1))
done
# An addr argument (the callee takes the address only) is parsed alike by the emitter and its oracle.
for src in tests/pathb-borrow/calls/addr_uninit_ok.ir tests/pathb-borrow/returned/addr_alias.ir; do
  mine || continue
  scripts/mrb.rb scripts/pathb-qbe-emit.rb --no-prune "$src" > "$tmp/addr.qbe"
  scripts/mrb.rb tests/mruby/oracle/pathb-qbe-emit.rb --no-prune "$src" > "$tmp/addr-oracle.qbe"
  cmp "$tmp/addr.qbe" "$tmp/addr-oracle.qbe"
  echo "ok   $src (emitter and oracle parse addr arguments)"
  pass=$((pass + 1))
done
# Heap contracts: an external result (operator new), external and addr void arguments (operator delete, placement new),
# and summary inference of both (an allocator's allocate and deallocate). Checked as the gate does, with inferred loan
# ends and summaries; the accepted modules are emitted alike by the emitter and its oracle.
# system-effects templates (tests/pathb-borrow/system/templates.effects) for (system) functions.
for src in tests/pathb-borrow/system/*.ir; do
  mine || continue
  want=$(head -1 "${src%.ir}.expect")
  rc=0
  scripts/mrb.rb scripts/pathb-borrowck.rb --infer-loan-ends --infer-summaries --emitted-only \
    --effects tests/pathb-borrow/system/templates.effects "$src" > "$tmp/out" 2>&1 || rc=$?
  if [ "$rc" != "$want" ] || ! diff -u <(tail -n +2 "${src%.ir}.expect") "$tmp/out"; then
    echo "FAIL $src: expected exit $want, got $rc"
    cat "$tmp/out"
    exit 1
  fi
  echo "ok   $src (system-effects templates)"
  pass=$((pass + 1))
done
# Iterator contracts (docs/notes/pathb-borrowck.md, "Iterators"), on a toy vector Vec and iterator It: into, loaded and
# uses sources, address-only (addr) owned loans and advance arguments.
#   range_ok           begin/end, ==, *it written, ++ and it++: checked; begin's exclusive and end's addr loans coexist
#   push_conflict      a push while begin's iterator is used: loan-conflict with begin's loan
#   end_push_conflict  a push while the end iterator is still compared: loan-conflict with end's addr loan
#   end_deref          a dereference through end's addr loan: refused
#   scope_end          an iterator dereferenced after its vector's scope: inactive-loan
#   ref_ok             iterating a reference parameter: the iterators hold the parameter's loan
#   ref_stale_end      a push through the parameter's loan ends the iterators it gave; comparing one is inactive-loan
#   ref_owned_push     the same for data()'s owned pointer (a mutation through a loan ends the owned pointers it gave)
#   unknown_deref      a default-constructed iterator: its dereference is refused
#   verify_body        a defined body is not checked against an iterator contract: refused
#   into_not_pointer, loaded_init, into_exclusive_read  malformed sources: refused alike by the checker, the emitter
#                      and its oracle
# The emitter and its oracle parse every module alike (identical QBE, or the same refusal).
for src in tests/pathb-borrow/iterators/*.ir; do
  mine || continue
  want=$(head -1 "${src%.ir}.expect")
  rc=0
  scripts/mrb.rb scripts/pathb-borrowck.rb --infer-loan-ends "$src" > "$tmp/out" 2>&1 || rc=$?
  if [ "$rc" != "$want" ] || ! diff -u <(tail -n +2 "${src%.ir}.expect") "$tmp/out"; then
    echo "FAIL $src: expected exit $want, got $rc"
    cat "$tmp/out"
    exit 1
  fi
  erc=0; orc=0
  scripts/mrb.rb scripts/pathb-qbe-emit.rb --no-prune "$src" > "$tmp/it.qbe" 2> "$tmp/it.err" || erc=$?
  scripts/mrb.rb tests/mruby/oracle/pathb-qbe-emit.rb --no-prune "$src" > "$tmp/it-oracle.qbe" 2> "$tmp/it-oracle.err" || orc=$?
  case "$src" in */into_*|*/loaded_*) ewant=3 ;; *) ewant=0 ;; esac
  if [ "$erc" != "$ewant" ] || [ "$orc" != "$ewant" ] || ! cmp -s "$tmp/it.qbe" "$tmp/it-oracle.qbe" || ! cmp -s "$tmp/it.err" "$tmp/it-oracle.err"; then
    echo "FAIL $src: emitter exit $erc, oracle exit $orc (expected $ewant, identical output)"
    cat "$tmp/it.err" "$tmp/it-oracle.err"
    exit 1
  fi
  echo "ok   $src (iterator contracts)"
  pass=$((pass + 1))
done
# The same through the C++ frontend and the gate's effects files (scripts/pathb-containers.effects): vector iterators
# and range-based for. // EXIT: gives the exit status, // DIAG: a line of the output.
for src in tests/pathb-borrow/iterators/*.cpp; do
  mine || continue
  NFCXX_PATHB_BORROW=1 scripts/pathb-dump.rb --ir "$src" > "$tmp/source.ir" 2>/dev/null
  want=$(sed -n 's,^// EXIT: ,,p' "$src"); pattern=$(sed -n 's,^// DIAG: ,,p' "$src")
  rc=0
  scripts/mrb.rb scripts/pathb-borrowck.rb --emitted-only --infer-summaries --infer-loan-ends \
    --effects scripts/pathb-runtime.effects --effects scripts/pathb-libc.effects --effects scripts/pathb-string.effects \
    --effects scripts/pathb-heap.effects --effects scripts/pathb-containers.effects "$tmp/source.ir" > "$tmp/out" 2>&1 || rc=$?
  if [ "$rc" != "$want" ] || ! grep -Fq -- "${pattern:-ok: local lifetime checks passed}" "$tmp/out"; then
    echo "FAIL $src: expected exit $want, got $rc"
    grep -v '^inferred:' "$tmp/out"
    exit 1
  fi
  echo "ok   $src (vector iterators)"
  pass=$((pass + 1))
done
# C++ output streams through the gate's effects files: std::ostringstream and its inserters
# (scripts/pathb-stdio.effects), whose classes have a virtual base (an opaque layout, be/nfcxx_ir.c ir_layout_opaque).
for src in tests/pathb-borrow/streams/*.cpp; do
  mine || continue
  NFCXX_PATHB_BORROW=1 scripts/pathb-dump.rb --ir "$src" > "$tmp/source.ir" 2>/dev/null
  want=$(sed -n 's,^// EXIT: ,,p' "$src"); pattern=$(sed -n 's,^// DIAG: ,,p' "$src")
  rc=0
  scripts/mrb.rb scripts/pathb-borrowck.rb --emitted-only --infer-summaries --infer-loan-ends \
    --effects scripts/pathb-runtime.effects --effects scripts/pathb-libc.effects --effects scripts/pathb-string.effects \
    --effects scripts/pathb-heap.effects --effects scripts/pathb-containers.effects --effects scripts/pathb-stdlib.effects \
    --effects scripts/pathb-stdio.effects "$tmp/source.ir" > "$tmp/out" 2>&1 || rc=$?
  if [ "$rc" != "$want" ] || ! grep -Fq -- "${pattern:-ok: local lifetime checks passed}" "$tmp/out"; then
    echo "FAIL $src: expected exit $want, got $rc"
    grep -v '^inferred:' "$tmp/out"
    exit 1
  fi
  echo "ok   $src (streams)"
  pass=$((pass + 1))
done
# std::string members, std::function and std::initializer_list through the C++ frontend (scripts/pathb-string.effects,
# scripts/pathb-containers.effects). // EXIT: gives the exit status, // DIAG: a line of the output.
for src in tests/pathb-borrow/strings/*.cpp tests/pathb-borrow/functions/*.cpp; do
  mine || continue
  NFCXX_PATHB_BORROW=1 scripts/pathb-dump.rb --ir "$src" > "$tmp/source.ir" 2>/dev/null
  want=$(sed -n 's,^// EXIT: ,,p' "$src"); pattern=$(sed -n 's,^// DIAG: ,,p' "$src")
  rc=0
  scripts/mrb.rb scripts/pathb-borrowck.rb --emitted-only --infer-summaries --infer-loan-ends \
    --effects scripts/pathb-runtime.effects --effects scripts/pathb-libc.effects --effects scripts/pathb-string.effects \
    --effects scripts/pathb-heap.effects --effects scripts/pathb-containers.effects --effects scripts/pathb-stdlib.effects \
    --effects scripts/pathb-stdio.effects "$tmp/source.ir" > "$tmp/out" 2>&1 || rc=$?
  if [ "$rc" != "$want" ] || ! grep -Fq -- "${pattern:-ok: local lifetime checks passed}" "$tmp/out"; then
    echo "FAIL $src: expected exit $want, got $rc"
    grep -v '^inferred:' "$tmp/out"
    exit 1
  fi
  echo "ok   $src (string and function contracts)"
  pass=$((pass + 1))
done
# std::map, std::set, std::unordered_map and std::unordered_set members that first-party code calls (find, begin, end,
# insert, emplace, erase, range-based for, iterator operations: scripts/pathb-stdlib.effects), checked as the build gate
# checks them. // EXIT: gives the exit status, // DIAG: a line of the output.
for src in tests/pathb-borrow/containers/*.cpp; do
  mine || continue
  NFCXX_PATHB_BORROW=1 scripts/pathb-dump.rb --ir "$src" > "$tmp/source.ir" 2>/dev/null
  want=$(sed -n 's,^// EXIT: ,,p' "$src"); pattern=$(sed -n 's,^// DIAG: ,,p' "$src")
  rc=0
  scripts/mrb.rb scripts/pathb-borrowck.rb --emitted-only --infer-summaries --infer-loan-ends \
    --effects scripts/pathb-runtime.effects --effects scripts/pathb-libc.effects --effects scripts/pathb-string.effects \
    --effects scripts/pathb-heap.effects --effects scripts/pathb-containers.effects --effects scripts/pathb-stdio.effects \
    --effects scripts/pathb-stdlib.effects "$tmp/source.ir" > "$tmp/out" 2>&1 || rc=$?
  if [ "$rc" != "$want" ] || ! grep -Fq -- "${pattern:-ok: local lifetime checks passed}" "$tmp/out"; then
    echo "FAIL $src: expected exit $want, got $rc"
    grep -v '^inferred:' "$tmp/out"
    exit 1
  fi
  echo "ok   $src (associative containers)"
  pass=$((pass + 1))
done
# std::deque, the vector members that keep or move elements (pointer elements, insert, erase, constructors, assignment),
# and std::array (refused): scripts/pathb-containers.effects, checked as the build gate checks them.
for src in tests/pathb-borrow/deques/*.cpp; do
  mine || continue
  NFCXX_PATHB_BORROW=1 scripts/pathb-dump.rb --ir "$src" > "$tmp/source.ir" 2>/dev/null
  want=$(sed -n 's,^// EXIT: ,,p' "$src"); pattern=$(sed -n 's,^// DIAG: ,,p' "$src")
  rc=0
  scripts/mrb.rb scripts/pathb-borrowck.rb --emitted-only --infer-summaries --infer-loan-ends \
    --effects scripts/pathb-runtime.effects --effects scripts/pathb-libc.effects --effects scripts/pathb-string.effects \
    --effects scripts/pathb-heap.effects --effects scripts/pathb-containers.effects --effects scripts/pathb-stdio.effects \
    --effects scripts/pathb-stdlib.effects "$tmp/source.ir" > "$tmp/out" 2>&1 || rc=$?
  if [ "$rc" != "$want" ] || ! grep -Fq -- "${pattern:-ok: local lifetime checks passed}" "$tmp/out"; then
    echo "FAIL $src: expected exit $want, got $rc"
    grep -v '^inferred:' "$tmp/out"
    exit 1
  fi
  echo "ok   $src (deque, vector members)"
  pass=$((pass + 1))
done
# libc and SQLite contracts (scripts/pathb-libc.effects, scripts/pathb-sqlite.effects) through the C++ frontend and the gate's
# effects files: // EXIT: gives the exit status, // DIAG: a line of the output.
for src in tests/pathb-borrow/libc2/*.cpp; do
  mine || continue
  NFCXX_PATHB_BORROW=1 scripts/pathb-dump.rb --ir "$src" > "$tmp/source.ir" 2>/dev/null
  want=$(sed -n 's,^// EXIT: ,,p' "$src"); pattern=$(sed -n 's,^// DIAG: ,,p' "$src")
  rc=0
  scripts/mrb.rb scripts/pathb-borrowck.rb --emitted-only --infer-summaries --infer-loan-ends $members_effects "$tmp/source.ir" > "$tmp/out" 2>&1 || rc=$?
  if [ "$rc" != "$want" ] || ! grep -Fq -- "${pattern:-ok: local lifetime checks passed}" "$tmp/out"; then
    echo "FAIL $src: expected exit $want, got $rc"
    grep -v '^inferred:' "$tmp/out"
    exit 1
  fi
  echo "ok   $src (libc and sqlite contracts)"
  pass=$((pass + 1))
done
# File and string streams, std::string_view, std::function with aggregate results, and the libc sleep, path and process
# calls (scripts/pathb-stdio.effects, pathb-string.effects, pathb-containers.effects, pathb-libc.effects): // EXIT: gives
# the exit status, // DIAG: a line of the output.
for src in tests/pathb-borrow/fstreams/*.cpp; do
  mine || continue
  NFCXX_PATHB_BORROW=1 scripts/pathb-dump.rb --ir "$src" > "$tmp/source.ir" 2>/dev/null
  want=$(sed -n 's,^// EXIT: ,,p' "$src"); pattern=$(sed -n 's,^// DIAG: ,,p' "$src")
  rc=0
  scripts/mrb.rb scripts/pathb-borrowck.rb --emitted-only --infer-summaries --infer-loan-ends $members_effects "$tmp/source.ir" > "$tmp/out" 2>&1 || rc=$?
  if [ "$rc" != "$want" ] || ! grep -Fq -- "${pattern:-ok: local lifetime checks passed}" "$tmp/out"; then
    echo "FAIL $src: expected exit $want, got $rc"
    grep -v '^inferred:' "$tmp/out"
    exit 1
  fi
  echo "ok   $src (stream, string_view, function and libc contracts)"
  pass=$((pass + 1))
done
# Library contracts of the third batch (tests/pathb-borrow/library3/*.cpp): unique_ptr with a deleter, string and
# istreambuf_iterator ranges, vector and string comparisons, std::filesystem::path and the libc process and stdio calls
# (// EXIT: the exit status, // DIAG: a line of the output).
for src in tests/pathb-borrow/library3/*.cpp; do
  mine || continue
  NFCXX_PATHB_BORROW=1 scripts/pathb-dump.rb --ir "$src" > "$tmp/source.ir" 2>/dev/null
  want=$(sed -n 's,^// EXIT: ,,p' "$src"); pattern=$(sed -n 's,^// DIAG: ,,p' "$src")
  rc=0
  scripts/mrb.rb scripts/pathb-borrowck.rb --emitted-only --infer-summaries --infer-loan-ends $members_effects "$tmp/source.ir" > "$tmp/out" 2>&1 || rc=$?
  if [ "$rc" != "$want" ] || ! grep -Fq -- "${pattern:-ok: local lifetime checks passed}" "$tmp/out"; then
    echo "FAIL $src: expected exit $want, got $rc"
    grep -v '^inferred:' "$tmp/out"
    exit 1
  fi
  echo "ok   $src (library contracts, third batch)"
  pass=$((pass + 1))
done
# Library contracts of the fourth batch (docs/notes/pathb-borrowck.md, "Library contracts, fourth batch"): the libstdc++ internals the
# broad census named most often (std::function's storage, destroy and construct, raw node storage, vector storage and relocation,
# optional's flag, shared_ptr, the atomic builtins, the stream sub-objects). library4/*.cpp: lowered C++ checked as the gate checks it
# (// EXIT: the exit status, // DIAG: a line of the output); library4/*.ir: toy modules whose (system) functions take their contracts
# from the real effects files, checked with every effects file (NAME.expect: the exit status, then the output).
for src in tests/pathb-borrow/library4/*.cpp; do
  mine || continue
  NFCXX_PATHB_BORROW=1 scripts/pathb-dump.rb --ir "$src" > "$tmp/source.ir" 2>/dev/null
  want=$(sed -n 's,^// EXIT: ,,p' "$src"); pattern=$(sed -n 's,^// DIAG: ,,p' "$src")
  rc=0
  scripts/mrb.rb scripts/pathb-borrowck.rb --emitted-only --infer-summaries --infer-loan-ends $members_effects "$tmp/source.ir" > "$tmp/out" 2>&1 || rc=$?
  if [ "$rc" != "$want" ] || ! grep -Fq -- "${pattern:-ok: local lifetime checks passed}" "$tmp/out"; then
    echo "FAIL $src: expected exit $want, got $rc"
    grep -v '^inferred:' "$tmp/out"
    exit 1
  fi
  echo "ok   $src (library contracts, fourth batch)"
  pass=$((pass + 1))
done
for src in tests/pathb-borrow/library4/*.ir; do
  mine || continue
  want=$(head -1 "${src%.ir}.expect")
  rc=0
  scripts/mrb.rb scripts/pathb-borrowck.rb --infer-loan-ends --infer-summaries --emitted-only $members_effects "$src" > "$tmp/out" 2>&1 || rc=$?
  if [ "$rc" != "$want" ] || ! diff -u <(tail -n +2 "${src%.ir}.expect") "$tmp/out"; then
    echo "FAIL $src: expected exit $want, got $rc"
    cat "$tmp/out"
    exit 1
  fi
  echo "ok   $src (library contracts, fourth batch)"
  pass=$((pass + 1))
done
# Library contracts of the fifth batch (docs/notes/pathb-borrowck.md, "Library contracts, fifth batch"): ranges copied into a vector's storage
# (initializer_list and pointer-range constructors, _M_range_initialize, the uninitialized copies) for element types that hold no local
# address, std::exception_ptr's count operations, and a vector of plain vectors. library5/*.cpp: lowered
# C++ checked as the gate checks it (// EXIT: the exit status, // DIAG: a line of the output); a *_refused.cpp is the must-reject mutation of
# the contract beside it (a pointer, std::string_view or std::reference_wrapper element, a local destination).
for src in tests/pathb-borrow/library5/*.cpp; do
  mine || continue
  NFCXX_PATHB_BORROW=1 scripts/pathb-dump.rb --ir "$src" > "$tmp/source.ir" 2>/dev/null
  want=$(sed -n 's,^// EXIT: ,,p' "$src"); pattern=$(sed -n 's,^// DIAG: ,,p' "$src")
  rc=0
  scripts/mrb.rb scripts/pathb-borrowck.rb --emitted-only --infer-summaries --infer-loan-ends $members_effects "$tmp/source.ir" > "$tmp/out" 2>&1 || rc=$?
  if [ "$rc" != "$want" ] || ! grep -Fq -- "${pattern:-ok: local lifetime checks passed}" "$tmp/out"; then
    echo "FAIL $src: expected exit $want, got $rc"
    grep -v '^inferred:' "$tmp/out"
    exit 1
  fi
  echo "ok   $src (library contracts, fifth batch)"
  pass=$((pass + 1))
done
# std::function from a lambda or functor and std::make_shared (docs/notes/pathb-borrowck.md, "std::function from a lambda"):
# function_lambda/*.cpp, lowered C++ checked as the gate checks it (// EXIT: the exit status, // DIAG: a line of the output). The
# accepted ones capture only plain data; the refused ones keep a local's address (a reference or pointer capture, a view, a
# pointer or reference member of the object make_shared builds).
for src in tests/pathb-borrow/function_lambda/*.cpp; do
  mine || continue
  NFCXX_PATHB_BORROW=1 scripts/pathb-dump.rb --ir "$src" > "$tmp/source.ir" 2>/dev/null
  want=$(sed -n 's,^// EXIT: ,,p' "$src"); pattern=$(sed -n 's,^// DIAG: ,,p' "$src")
  rc=0
  scripts/mrb.rb scripts/pathb-borrowck.rb --emitted-only --infer-summaries --infer-loan-ends $members_effects "$tmp/source.ir" > "$tmp/out" 2>&1 || rc=$?
  if [ "$rc" != "$want" ] || ! grep -Fq -- "${pattern:-ok: local lifetime checks passed}" "$tmp/out"; then
    echo "FAIL $src: expected exit $want, got $rc"
    grep -v '^inferred:' "$tmp/out"
    exit 1
  fi
  echo "ok   $src (std::function from a lambda, make_shared)"
  pass=$((pass + 1))
done
# Virtual calls (docs/notes/pathb-borrowck.md, "Virtual calls"): indirect/*.cpp, lowered C++ checked as the gate checks it (// EXIT:
# the exit status, // DIAG: a line of the output). The accepted ones call a virtual function of a closed class (an anonymous
# namespace) or on a local object; the refused ones are open classes, objects whose class is not known, function pointers, a join
# of overrides with different effects, and multiple inheritance.
for src in tests/pathb-borrow/indirect/*.cpp; do
  mine || continue
  NFCXX_PATHB_BORROW=1 scripts/pathb-dump.rb --ir "$src" > "$tmp/source.ir" 2>/dev/null
  want=$(sed -n 's,^// EXIT: ,,p' "$src"); pattern=$(sed -n 's,^// DIAG: ,,p' "$src")
  rc=0
  scripts/mrb.rb scripts/pathb-borrowck.rb --emitted-only --infer-summaries --infer-loan-ends $members_effects "$tmp/source.ir" > "$tmp/out" 2>&1 || rc=$?
  if [ "$rc" != "$want" ] || ! grep -Fq -- "${pattern:-ok: local lifetime checks passed}" "$tmp/out"; then
    echo "FAIL $src: expected exit $want, got $rc"
    grep -v '^inferred:' "$tmp/out"
    exit 1
  fi
  echo "ok   $src (virtual calls)"
  pass=$((pass + 1))
done
# Header reads (tests/pathb-borrow/header, "Header reads") run in the same two loops: a (header T) argument (size, empty, capacity of a
# container) beside a live element reference or iterator is accepted, every call that may reallocate still conflicts, and so does a header
# read while the container itself is borrowed; form_header*.ir are the contract form accepted, and a non-struct (header int) rejected,
# by all three parsers.
# Disjoint element references (docs/notes/pathb-borrowck.md, "Disjoint element references"): the (owned K KIND (index N)) and
# (owned K KIND (elem N)) sources through the C++ frontend and the gate's effects files, and on a toy vector. In a .cpp,
# // EXIT: is the exit status, each // DIAG: line a line the output must contain (all of them), and each // CONTRACT: line a
# declared call-effects form appended to the module (a function that takes the vector by reference is checked against it:
# an inferred summary of one that only passes the vector on is external, which checks nothing).
for src in tests/pathb-borrow/elements/*.cpp tests/pathb-borrow/header/*.cpp; do
  mine || continue
  NFCXX_PATHB_BORROW=1 scripts/pathb-dump.rb --ir "$src" > "$tmp/source.ir" 2>/dev/null
  sed -n 's,^// CONTRACT: ,,p' "$src" >> "$tmp/source.ir"
  want=$(sed -n 's,^// EXIT: ,,p' "$src")
  rc=0
  scripts/mrb.rb scripts/pathb-borrowck.rb --emitted-only --infer-summaries --infer-loan-ends $members_effects "$tmp/source.ir" > "$tmp/out" 2>&1 || rc=$?
  if [ "$rc" != "$want" ]; then
    echo "FAIL $src: expected exit $want, got $rc"
    grep -v '^inferred:' "$tmp/out"
    exit 1
  fi
  sed -n 's,^// DIAG: ,,p' "$src" > "$tmp/diags"
  while IFS= read -r line; do
    grep -Fq -- "$line" "$tmp/out" || { echo "FAIL $src: no line '$line' in the output"; grep -v '^inferred:' "$tmp/out"; exit 1; }
  done < "$tmp/diags"
  echo "ok   $src (disjoint element references)"
  pass=$((pass + 1))
done
# The same sources on a toy Vec: the checker's verdict, and the emitter and its oracle agreeing on every module (identical
# QBE or the same refusal).
#   form_two_consts, form_elem  indices 0 and 1, and (elem 0) against index 1: both live, checked
#   form_same_const, form_push  the same index twice, and a push, while an element reference is live
#   form_index_not_value, form_index_addr, form_elem_void  malformed sources: refused or rejected alike by all three parsers
for src in tests/pathb-borrow/elements/*.ir tests/pathb-borrow/header/*.ir; do
  mine || continue
  want=$(head -1 "${src%.ir}.expect")
  rc=0
  scripts/mrb.rb scripts/pathb-borrowck.rb --infer-loan-ends "$src" > "$tmp/out" 2>&1 || rc=$?
  if [ "$rc" != "$want" ] || ! diff -u <(tail -n +2 "${src%.ir}.expect") "$tmp/out"; then
    echo "FAIL $src: expected exit $want, got $rc"
    cat "$tmp/out"
    exit 1
  fi
  erc=0; orc=0
  scripts/mrb.rb scripts/pathb-qbe-emit.rb --no-prune "$src" > "$tmp/it.qbe" 2> "$tmp/it.err" || erc=$?
  scripts/mrb.rb tests/mruby/oracle/pathb-qbe-emit.rb --no-prune "$src" > "$tmp/it-oracle.qbe" 2> "$tmp/it-oracle.err" || orc=$?
  case "$src" in */form_index_not_value*|*/form_elem_void*) ewant=3 ;; */form_index_addr*|*/form_header_scalar*) ewant=1 ;; *) ewant=0 ;; esac
  if [ "$erc" != "$ewant" ] || [ "$orc" != "$ewant" ] || ! cmp -s "$tmp/it.qbe" "$tmp/it-oracle.qbe" || ! cmp -s "$tmp/it.err" "$tmp/it-oracle.err"; then
    echo "FAIL $src: emitter exit $erc, oracle exit $orc (expected $ewant, identical output)"
    cat "$tmp/it.err" "$tmp/it-oracle.err"
    exit 1
  fi
  echo "ok   $src (element sources)"
  pass=$((pass + 1))
done
# A declared (span T) contract (docs/notes/pathb-borrowck.md, "Spans"): the checker verifies the body against it, the QBE
# emitter and its oracle parse it, a non-scalar pointee is refused by each, and a body that writes through the pointer it
# moved is refused.
span=tests/pathb-borrow/members/span_declared.ir
rc=0; scripts/mrb.rb scripts/pathb-borrowck.rb --infer-loan-ends "$span" > "$tmp/out" 2>&1 || rc=$?
[ "$rc" = 0 ] || { echo "FAIL $span: the checker did not accept the declared span contract"; cat "$tmp/out"; exit 1; }
for emitter in scripts/pathb-qbe-emit.rb tests/mruby/oracle/pathb-qbe-emit.rb; do
  rc=0; scripts/mrb.rb "$emitter" --no-prune "$span" > "$tmp/out" 2>&1 || rc=$?
  [ "$rc" = 0 ] || { echo "FAIL $emitter rejected $span"; cat "$tmp/out"; exit 1; }
done
for emitter in scripts/pathb-borrowck.rb scripts/pathb-qbe-emit.rb tests/mruby/oracle/pathb-qbe-emit.rb; do
  rc=0
  sed 's/(span int)/(span (struct "X"))/' "$span" > "$tmp/span-bad.ir"
  scripts/mrb.rb "$emitter" "$tmp/span-bad.ir" > "$tmp/out" 2>&1 || rc=$?
  [ "$rc" != 0 ] && grep -Fq 'span effects require a scalar argument' "$tmp/out" || { echo "FAIL $emitter accepted a span of a struct"; cat "$tmp/out"; exit 1; }
  echo "ok   $emitter parses span contracts"
  pass=$((pass + 1))
done
sed 's/(let %4 int (load int %3))/(store int %3 (const int 1)) (let %4 int (const int 0))/' "$span" > "$tmp/span-write.ir"
rc=0; scripts/mrb.rb scripts/pathb-borrowck.rb --infer-loan-ends "$tmp/span-write.ir" > "$tmp/out" 2>&1 || rc=$?
[ "$rc" = 3 ] && grep -Fq 'store through a dynamic index into memory of unknown extent' "$tmp/out" || { echo "FAIL a span body that writes was not refused"; cat "$tmp/out"; exit 1; }
echo "ok   a span body that writes through its pointer is refused"
pass=$((pass + 1))
for src in tests/pathb-borrow/heap/*.ir; do
  mine || continue
  want=$(head -1 "${src%.ir}.expect")
  rc=0
  scripts/mrb.rb scripts/pathb-borrowck.rb --infer-loan-ends --infer-summaries "$src" > "$tmp/out" 2>&1 || rc=$?
  if [ "$rc" != "$want" ] || ! diff -u <(tail -n +2 "${src%.ir}.expect") "$tmp/out"; then
    echo "FAIL $src: expected exit $want, got $rc"
    cat "$tmp/out"
    exit 1
  fi
  if [ "$want" = 0 ]; then
    scripts/mrb.rb scripts/pathb-qbe-emit.rb --no-prune "$src" > "$tmp/heap.qbe"
    scripts/mrb.rb tests/mruby/oracle/pathb-qbe-emit.rb --no-prune "$src" > "$tmp/heap-oracle.qbe"
    cmp "$tmp/heap.qbe" "$tmp/heap-oracle.qbe"
  fi
  echo "ok   $src"
  pass=$((pass + 1))
done
for src in tests/pathb-borrow/calls/cstr_*_ok.ir tests/pathb-borrow/calls/counted_*_ok.ir tests/pathb-borrow/calls/str_*_ok.ir tests/pathb-borrow/calls/throw_external_ok.ir; do
  mine || continue
  scripts/mrb.rb scripts/pathb-qbe-emit.rb --no-prune "$src" > "$tmp/string.qbe"
  scripts/mrb.rb tests/mruby/oracle/pathb-qbe-emit.rb --no-prune "$src" > "$tmp/string-oracle.qbe"
  cmp "$tmp/string.qbe" "$tmp/string-oracle.qbe"
  echo "ok   $src (emitter and oracle accept the string contract)"
  pass=$((pass + 1))
done
# Counted writes and unknown results ((counted-init T K), (counted-write T K), (returns (ptr T) (unknown))) are parsed alike
# by the checker, the QBE emitter and its oracle: a counted write without its count, and an unknown result that is not
# a pointer, are malformed for each.
for emitter in scripts/pathb-borrowck.rb scripts/pathb-qbe-emit.rb tests/mruby/oracle/pathb-qbe-emit.rb; do
  for bad in 's/(counted-init unsigned_char 2)/(counted-init unsigned_char)/;call argument effect form' \
             's/(returns (ptr void) (unknown))/(returns int (unknown))/;unknown result contract form'; do
    rc=0
    sed "${bad%%;*}" tests/pathb-borrow/calls/counted_init_const_ok.ir > "$tmp/counted-bad.ir"
    opt=--no-prune; [ "$emitter" != scripts/pathb-borrowck.rb ] || opt=--infer-loan-ends
    scripts/mrb.rb "$emitter" $opt "$tmp/counted-bad.ir" > "$tmp/out" 2>&1 || rc=$?
    [ "$rc" != 0 ] && grep -Fq "${bad#*;}" "$tmp/out" || { echo "FAIL $emitter accepted a malformed counted write ($bad)"; cat "$tmp/out"; exit 1; }
  done
  echo "ok   $emitter rejects malformed counted writes and unknown results"
  pass=$((pass + 1))
done
# (counted-write-str T K) takes exactly one count, in the checker, the QBE emitter and its oracle; a (success ...) result
# with it is refused by the checker.
for emitter in scripts/pathb-borrowck.rb scripts/pathb-qbe-emit.rb tests/mruby/oracle/pathb-qbe-emit.rb; do
  rc=0
  sed 's/(counted-write-str char 1)/(counted-write-str char 1 1)/' tests/pathb-borrow/calls/str_write_ok.ir > "$tmp/str-bad.ir"
  opt=--no-prune; [ "$emitter" != scripts/pathb-borrowck.rb ] || opt=--infer-loan-ends
  scripts/mrb.rb "$emitter" $opt "$tmp/str-bad.ir" > "$tmp/out" 2>&1 || rc=$?
  [ "$rc" != 0 ] && grep -Fq 'call argument effect form' "$tmp/out" || { echo "FAIL $emitter accepted a counted-write-str with two counts"; cat "$tmp/out"; exit 1; }
  echo "ok   $emitter rejects a counted-write-str with two counts"
  pass=$((pass + 1))
done
rc=0
sed 's/(returns int)/(returns int (success zero))/' tests/pathb-borrow/calls/str_write_ok.ir > "$tmp/str-bad.ir"
scripts/mrb.rb scripts/pathb-borrowck.rb --infer-loan-ends "$tmp/str-bad.ir" > "$tmp/out" 2>&1 || rc=$?
[ "$rc" = 3 ] && grep -Fq 'a string write holds unconditionally' "$tmp/out" || { echo "FAIL a counted-write-str with a success condition was accepted"; cat "$tmp/out"; exit 1; }
echo "ok   a counted-write-str has no success condition"
pass=$((pass + 1))
# (success nonzero) (docs/notes/pathb-borrowck.md, "Out-parameters written on success"): a bool or integer result is nonzero
# where the call succeeded. It takes no operand and is parsed alike by the checker, the QBE emitter and its oracle; the
# checker also refuses it on a result that is not an int, long or bool.
for emitter in scripts/pathb-borrowck.rb scripts/pathb-qbe-emit.rb tests/mruby/oracle/pathb-qbe-emit.rb; do
  opt=--no-prune; [ "$emitter" != scripts/pathb-borrowck.rb ] || opt=--infer-loan-ends
  for bad in 's/"fill" (returns int)/"fill" (returns int (success nonzero extra))/' 's/"fill" (returns int)/"fill" (returns int (success maybe))/' \
             's/"fill" (returns int)/"fill" (returns int (success nonzero) (success zero))/'; do
    rc=0
    sed "$bad" tests/pathb-borrow/calls/str_write_ok.ir > "$tmp/succ-bad.ir"
    scripts/mrb.rb "$emitter" $opt "$tmp/succ-bad.ir" > "$tmp/out" 2>&1 || rc=$?
    [ "$rc" != 0 ] && grep -Fq 'success contract form' "$tmp/out" || { echo "FAIL $emitter accepted a malformed success form ($bad)"; cat "$tmp/out"; exit 1; }
  done
  rc=0
  sed 's/"fill" (returns int)/"fill" (returns int (success nonzero))/' tests/pathb-borrow/calls/str_write_ok.ir > "$tmp/succ-ok.ir"
  scripts/mrb.rb "$emitter" $opt "$tmp/succ-ok.ir" > "$tmp/out" 2>&1 || rc=$?
  [ "$rc" = 0 ] || { echo "FAIL $emitter rejected (success nonzero)"; cat "$tmp/out"; exit 1; }
  echo "ok   $emitter accepts (success nonzero) and rejects malformed success forms"
  pass=$((pass + 1))
done
rc=0
sed 's/"fill" (returns int)/"fill" (returns short (success nonzero))/' tests/pathb-borrow/calls/str_write_ok.ir > "$tmp/succ-short.ir"
scripts/mrb.rb scripts/pathb-borrowck.rb --infer-loan-ends "$tmp/succ-short.ir" > "$tmp/out" 2>&1 || rc=$?
[ "$rc" = 3 ] && grep -Fq 'success contracts require an integer result' "$tmp/out" || { echo "FAIL (success nonzero) on a short result was accepted"; cat "$tmp/out"; exit 1; }
echo "ok   (success nonzero) needs an int, long or bool result"
pass=$((pass + 1))
# noreturn (docs/notes/pathb-borrowck.md, "noreturn"): a (noreturn) summary, declared or inferred from a body that no normal
# return reaches, ends the path at a call; each fixture runs with summary inference and inferred loan ends.
for src in tests/pathb-borrow/noreturn/*.ir; do
  mine || continue
  expected=${src%.ir}.expect
  want=$(head -1 "$expected")
  rc=0
  scripts/mrb.rb scripts/pathb-borrowck.rb --infer-summaries --infer-loan-ends "$src" > "$tmp/out" 2>&1 || rc=$?
  if [ "$rc" != "$want" ] || ! diff -u <(tail -n +2 "$expected") "$tmp/out"; then
    echo "FAIL $src: expected exit $want, got $rc"
    exit 1
  fi
  echo "ok   $src"
  pass=$((pass + 1))
done
# The three parsers accept (nothrow noreturn) and reject other second words.
for emitter in scripts/pathb-borrowck.rb scripts/pathb-qbe-emit.rb tests/mruby/oracle/pathb-qbe-emit.rb; do
  opt=--no-prune; [ "$emitter" != scripts/pathb-borrowck.rb ] || opt=--infer-loan-ends
  scripts/mrb.rb "$emitter" $opt tests/pathb-borrow/noreturn/declared_ok.ir > "$tmp/out" 2>&1 || { echo "FAIL $emitter rejected (nothrow noreturn)"; cat "$tmp/out"; exit 1; }
  rc=0
  sed 's/(nothrow noreturn)/(nothrow never)/' tests/pathb-borrow/noreturn/declared_ok.ir > "$tmp/nr-bad.ir"
  scripts/mrb.rb "$emitter" $opt "$tmp/nr-bad.ir" > "$tmp/out" 2>&1 || rc=$?
  [ "$rc" != 0 ] || { echo "FAIL $emitter accepted (nothrow never)"; exit 1; }
  echo "ok   $emitter noreturn contract form"
  pass=$((pass + 1))
done
# Lowered C++ with a [[noreturn]] helper (`fail`): the helper's summary is inferred noreturn, so the path after a call to it is
# dead. EXIT and DIAG with --emitted-only (the std::string effects cover the helper, not the whole library).
for src in tests/pathb-borrow/noreturn/*.cpp; do
  mine || continue
  NFCXX_PATHB_BORROW=1 scripts/pathb-dump.rb --ir "$src" > "$tmp/source.ir" 2>/dev/null
  want=$(sed -n 's,^// EXIT: ,,p' "$src"); pattern=$(sed -n 's,^// DIAG: ,,p' "$src")
  rc=0
  scripts/mrb.rb scripts/pathb-borrowck.rb --emitted-only --infer-summaries --infer-loan-ends $members_effects "$tmp/source.ir" > "$tmp/out" 2>&1 || rc=$?
  if [ "$rc" != "$want" ] || ! grep -Fq -- "$pattern" "$tmp/out"; then
    echo "FAIL $src: expected exit $want, got $rc"
    cat "$tmp/out"
    exit 1
  fi
  echo "ok   $src"
  pass=$((pass + 1))
done
# Reference members reached by value and through pointers (docs/notes/pathb-borrowck.md, "Reference members", "By-value and
# external objects"): a closure passed by value, an object in external memory, and the must-reject cases (a local struct
# bound to a local, returned, escaping, or used after either dies). EXIT and DIAG with --emitted-only, ALL without it.
for src in tests/pathb-borrow/refmembers/*.cpp; do
  mine || continue
  NFCXX_PATHB_BORROW=1 scripts/pathb-dump.rb --ir "$src" > "$tmp/source.ir" 2>/dev/null
  for options in "--emitted-only" ""; do
    want=$(sed -n 's,^// EXIT: ,,p' "$src"); pattern=$(sed -n 's,^// DIAG: ,,p' "$src")
    [ -n "$options" ] || { want=$(sed -n 's,^// ALL: ,,p' "$src"); pattern=""; }
    rc=0
    scripts/mrb.rb scripts/pathb-borrowck.rb $options --infer-summaries --infer-loan-ends $members_effects "$tmp/source.ir" > "$tmp/out" 2>&1 || rc=$?
    if [ "$rc" != "$want" ] || ! grep -Fq -- "$pattern" "$tmp/out"; then
      echo "FAIL $src (${options:-all functions}): expected exit $want, got $rc"
      cat "$tmp/out"
      exit 1
    fi
    echo "ok   $src (${options:-all functions})"
    pass=$((pass + 1))
  done
done
# Plain pointer members (docs/notes/pathb-borrowck.md, "Pointer members that a method reads through"): `(held K OFF MODE)` on a
# pointer member that is not a reference member, with the must-reject cases (a null, uninitialized or dangling member, a member
# the callee rebinds or frees, a pointee that another argument or member aliases and a mutation reaches, a pointee that
# a vector growth moved). EXIT and DIAG with --emitted-only, ALL without it.
for src in tests/pathb-borrow/ptrmembers/*.cpp; do
  mine || continue
  NFCXX_PATHB_BORROW=1 scripts/pathb-dump.rb --ir "$src" > "$tmp/source.ir" 2>/dev/null
  for options in "--emitted-only" ""; do
    want=$(sed -n 's,^// EXIT: ,,p' "$src"); pattern=$(sed -n 's,^// DIAG: ,,p' "$src")
    [ -n "$options" ] || { want=$(sed -n 's,^// ALL: ,,p' "$src"); pattern=""; }
    rc=0
    scripts/mrb.rb scripts/pathb-borrowck.rb $options --infer-summaries --infer-loan-ends $members_effects "$tmp/source.ir" > "$tmp/out" 2>&1 || rc=$?
    if [ "$rc" != "$want" ] || ! grep -Fq -- "$pattern" "$tmp/out"; then
      echo "FAIL $src (${options:-all functions}): expected exit $want, got $rc"
      cat "$tmp/out"
      exit 1
    fi
    echo "ok   $src (${options:-all functions})"
    pass=$((pass + 1))
  done
done
# The contracts inference gives a plain pointer member are declared ones in ptrmembers/declared/declared.ir: the checker verifies
# the bodies (an over-narrow mode is an error, an offset that is no pointer member is refused), and the QBE emitter and its oracle
# parse the form as they parse a reference member's.
decl=tests/pathb-borrow/ptrmembers/declared/declared.ir
rc=0; scripts/mrb.rb scripts/pathb-borrowck.rb --infer-loan-ends "$decl" > "$tmp/out" 2>&1 || rc=$?
[ "$rc" = 0 ] || { echo "FAIL $decl: the checker did not accept the declared pointer member contracts"; cat "$tmp/out"; exit 1; }
for emitter in scripts/pathb-qbe-emit.rb tests/mruby/oracle/pathb-qbe-emit.rb; do
  rc=0; scripts/mrb.rb "$emitter" --no-prune "$decl" > "$tmp/out" 2>&1 || rc=$?
  [ "$rc" = 0 ] || { echo "FAIL $emitter rejected $decl"; cat "$tmp/out"; exit 1; }
done
for bad in 's/(held 0 0 write)/(held 0 0 read)/;write-through-shared-loan' \
           's/(held 0 0 write)/(held 0 8 write)/;held effects name a reference or pointer member' \
           's/(held 0 0 write)/(held 0 0 modify)/;held contract form'; do
  pattern=${bad#*;}
  rc=0
  sed "${bad%%;*}" "$decl" > "$tmp/held-bad.ir"
  scripts/mrb.rb scripts/pathb-borrowck.rb --infer-loan-ends "$tmp/held-bad.ir" > "$tmp/out" 2>&1 || rc=$?
  [ "$rc" != 0 ] && grep -Fq "$pattern" "$tmp/out" || { echo "FAIL the checker accepted a bad pointer member contract ($bad)"; cat "$tmp/out"; exit 1; }
  echo "ok   declared pointer member contract rejected ($pattern)"
  pass=$((pass + 1))
done
# (held K OFF span), an indexed pointer member ("Pointer members that a method indexes"), declared by hand: the checker verifies the
# body and the caller's array, both emitters parse the form, and the body is refused under a contract that grants one object only.
decl=tests/pathb-borrow/ptrmembers/declared/declared_span.ir
rc=0; scripts/mrb.rb scripts/pathb-borrowck.rb --infer-loan-ends "$decl" > "$tmp/out" 2>&1 || rc=$?
[ "$rc" = 0 ] || { echo "FAIL $decl: the checker did not accept the declared indexed pointer member contract"; cat "$tmp/out"; exit 1; }
for emitter in scripts/pathb-qbe-emit.rb tests/mruby/oracle/pathb-qbe-emit.rb; do
  rc=0; scripts/mrb.rb "$emitter" --no-prune "$decl" > "$tmp/out" 2>&1 || rc=$?
  [ "$rc" = 0 ] || { echo "FAIL $emitter rejected $decl"; cat "$tmp/out"; exit 1; }
done
echo "ok   $decl"
pass=$((pass + 1))
for bad in 's/(held 0 0 span)/(held 0 0 read)/;pointer arithmetic requires a local array object' \
           's/(held 0 0 span)/(held 0 8 span)/;held effects name a reference or pointer member'; do
  pattern=${bad#*;}
  rc=0
  sed "${bad%%;*}" "$decl" > "$tmp/held-bad.ir"
  scripts/mrb.rb scripts/pathb-borrowck.rb --infer-loan-ends "$tmp/held-bad.ir" > "$tmp/out" 2>&1 || rc=$?
  [ "$rc" != 0 ] && grep -Fq "$pattern" "$tmp/out" || { echo "FAIL the checker accepted a bad indexed pointer member contract ($bad)"; cat "$tmp/out"; exit 1; }
  echo "ok   declared indexed pointer member contract rejected ($pattern)"
  pass=$((pass + 1))
done
# Provenance of pointers (docs/notes/pathb-borrowck.md, "Provenance, fourth round"): the pointers a by-value argument holds,
# a library result that is its destination, and into effects whose destination is external memory. EXIT and DIAG with
# --emitted-only, ALL without it.
for src in tests/pathb-borrow/provenance2/*.cpp; do
  mine || continue
  NFCXX_PATHB_BORROW=1 scripts/pathb-dump.rb --ir "$src" > "$tmp/source.ir" 2>/dev/null
  for options in "--emitted-only" ""; do
    want=$(sed -n 's,^// EXIT: ,,p' "$src"); pattern=$(sed -n 's,^// DIAG: ,,p' "$src")
    [ -n "$options" ] || { want=$(sed -n 's,^// ALL: ,,p' "$src"); pattern=""; }
    rc=0
    scripts/mrb.rb scripts/pathb-borrowck.rb $options --infer-summaries --infer-loan-ends $members_effects "$tmp/source.ir" > "$tmp/out" 2>&1 || rc=$?
    if [ "$rc" != "$want" ] || ! grep -Fq -- "$pattern" "$tmp/out"; then
      echo "FAIL $src (${options:-all functions}): expected exit $want, got $rc"
      cat "$tmp/out"
      exit 1
    fi
    echo "ok   $src (${options:-all functions})"
    pass=$((pass + 1))
  done
done
# Library contracts of the sixth batch (docs/notes/pathb-borrowck.md, "Library contracts, sixth batch"): std::move/forward/addressof, the
# associative containers' erase(iterator), std::string insert/erase by iterator, std::string_view comparisons and searches, algorithms over
# scalar ranges tied to one container, std::unique_ptr moved into containers, istringstream from a string rvalue and shrink_to_fit.
# library6/*.cpp: lowered C++ checked as the gate checks it (// EXIT: the exit status, // DIAG: a line of the output); the accepted ones
# and the must-reject mutations (a stale iterator or reference, a range of two objects, an element type with program code, a local's
# address given to a unique_ptr), and known_*.cpp for the current behaviour of a known gap.
for src in tests/pathb-borrow/library6/*.cpp; do
  mine || continue
  NFCXX_PATHB_BORROW=1 scripts/pathb-dump.rb --ir "$src" > "$tmp/source.ir" 2>/dev/null
  want=$(sed -n 's,^// EXIT: ,,p' "$src"); pattern=$(sed -n 's,^// DIAG: ,,p' "$src")
  rc=0
  scripts/mrb.rb scripts/pathb-borrowck.rb --emitted-only --infer-summaries --infer-loan-ends $members_effects "$tmp/source.ir" > "$tmp/out" 2>&1 || rc=$?
  if [ "$rc" != "$want" ] || ! grep -Fq -- "${pattern:-ok: local lifetime checks passed}" "$tmp/out"; then
    echo "FAIL $src: expected exit $want, got $rc"
    grep -v '^inferred:' "$tmp/out"
    exit 1
  fi
  echo "ok   $src (library contracts, sixth batch)"
  pass=$((pass + 1))
done
# Library contracts of the seventh batch (docs/notes/pathb-borrowck.md, "Library contracts, seventh batch"): <math.h> functions, the inserters of
# a pointer and a std::string_view, the <iomanip> and ios_base manipulators, std::char_traits<char>::copy/move, the (const char *, n)
# overloads of std::string's insert and replace, std::less<T *>, std::system_category and std::error_code's equality.
# library7/*.cpp: lowered C++ checked as the gate checks it (// EXIT: the exit status, // DIAG: a line of the output); the accepted ones
# and the must-reject mutations (an uninitialized or ended operand, a stale view, a count past a local buffer, a program's manipulator).
for src in tests/pathb-borrow/library7/*.cpp; do
  mine || continue
  NFCXX_PATHB_BORROW=1 scripts/pathb-dump.rb --ir "$src" > "$tmp/source.ir" 2>/dev/null
  want=$(sed -n 's,^// EXIT: ,,p' "$src"); pattern=$(sed -n 's,^// DIAG: ,,p' "$src")
  rc=0
  scripts/mrb.rb scripts/pathb-borrowck.rb --emitted-only --infer-summaries --infer-loan-ends $members_effects "$tmp/source.ir" > "$tmp/out" 2>&1 || rc=$?
  if [ "$rc" != "$want" ] || ! grep -Fq -- "${pattern:-ok: local lifetime checks passed}" "$tmp/out"; then
    echo "FAIL $src: expected exit $want, got $rc"
    grep -v '^inferred:' "$tmp/out"
    exit 1
  fi
  echo "ok   $src (library contracts, seventh batch)"
  pass=$((pass + 1))
done
# Library contracts of the eighth batch (docs/notes/pathb-borrowck.md, "Library contracts, eighth batch"): POSIX mutexes, condition variables and
# read-write locks with std::mutex, lock_guard, unique_lock, shared_lock and condition_variable, the size-suffixed atomic builtins and thread_local
# destructors, string literals forwarded into pairs, maps and vectors, std::exception_ptr, std::swap of `void *`, `is >> std::ws` and std::vector<bool>.
# library8/*.cpp: lowered C++ checked as the gate checks it (// EXIT: the exit status, // DIAG: a line of the output); the accepted ones and the
# must-reject mutations (an ended lock object, a local atomic, a local array kept by address, an uninitialized array, a stale bit reference or iterator).
for src in tests/pathb-borrow/library8/*.cpp; do
  mine || continue
  NFCXX_PATHB_BORROW=1 scripts/pathb-dump.rb --ir "$src" > "$tmp/source.ir" 2>/dev/null
  want=$(sed -n 's,^// EXIT: ,,p' "$src"); pattern=$(sed -n 's,^// DIAG: ,,p' "$src")
  rc=0
  scripts/mrb.rb scripts/pathb-borrowck.rb --emitted-only --infer-summaries --infer-loan-ends $members_effects "$tmp/source.ir" > "$tmp/out" 2>&1 || rc=$?
  if [ "$rc" != "$want" ] || ! grep -Fq -- "${pattern:-ok: local lifetime checks passed}" "$tmp/out"; then
    echo "FAIL $src: expected exit $want, got $rc"
    grep -v '^inferred:' "$tmp/out"
    exit 1
  fi
  echo "ok   $src (library contracts, eighth batch)"
  pass=$((pass + 1))
done
# Library contracts of the ninth batch (docs/notes/pathb-borrowck.md, "Library contracts, ninth batch"): std::minmax of builtin values (and the pair of
# references it builds), vector<std::pair<A, B>>::emplace_back(a, b), and the guard on every vector::emplace_back that the element keeps no local address.
# library9/*.cpp: lowered C++ checked as the gate checks it (// EXIT: the exit status, // DIAG: a line of the output); the accepted ones and the
# must-reject mutations (a pair of references that outlives an argument, a temporary, a reallocation under a live reference, an element that keeps an address).
for src in tests/pathb-borrow/library9/*.cpp; do
  mine || continue
  NFCXX_PATHB_BORROW=1 scripts/pathb-dump.rb --ir "$src" > "$tmp/source.ir" 2>/dev/null
  want=$(sed -n 's,^// EXIT: ,,p' "$src"); pattern=$(sed -n 's,^// DIAG: ,,p' "$src")
  rc=0
  scripts/mrb.rb scripts/pathb-borrowck.rb --emitted-only --infer-summaries --infer-loan-ends $members_effects "$tmp/source.ir" > "$tmp/out" 2>&1 || rc=$?
  if [ "$rc" != "$want" ] || ! grep -Fq -- "${pattern:-ok: local lifetime checks passed}" "$tmp/out"; then
    echo "FAIL $src: expected exit $want, got $rc"
    grep -v '^inferred:' "$tmp/out"
    exit 1
  fi
  echo "ok   $src (library contracts, ninth batch)"
  pass=$((pass + 1))
done
# Library contracts of the tenth batch (docs/notes/pathb-borrowck.md, "Library contracts, tenth batch"): the word read of std::bitset.
# Also the system calls and clocks, and "Locales, hashing and the smaller library callees": a vector of pointers from an initializer list,
# arrays of a class with a destructor (__cxa_vec_dtor), locales and facets, the hash of bytes, the rehash policy, std::thread::join.
# library10/*.cpp: lowered C++ checked as the gate checks it (// EXIT: the exit status, // DIAG: a line of the output).
for src in tests/pathb-borrow/library10/*.cpp; do
  mine || continue
  NFCXX_PATHB_BORROW=1 scripts/pathb-dump.rb --ir "$src" > "$tmp/source.ir" 2>/dev/null
  want=$(sed -n 's,^// EXIT: ,,p' "$src"); pattern=$(sed -n 's,^// DIAG: ,,p' "$src")
  rc=0
  scripts/mrb.rb scripts/pathb-borrowck.rb --emitted-only --infer-summaries --infer-loan-ends $members_effects "$tmp/source.ir" > "$tmp/out" 2>&1 || rc=$?
  if [ "$rc" != "$want" ] || ! grep -Fq -- "${pattern:-ok: local lifetime checks passed}" "$tmp/out"; then
    echo "FAIL $src: expected exit $want, got $rc"
    grep -v '^inferred:' "$tmp/out"
    exit 1
  fi
  echo "ok   $src (library contracts, tenth batch)"
  pass=$((pass + 1))
done
# Closures that hold references (docs/notes/pathb-borrowck.md, "Loan-carrying closures"): closures/*.cpp, lowered C++ checked as the gate
# checks it (// EXIT: the exit status, // DIAG: a line of the output). algo_*: a by-value closure that a library algorithm only calls
# (sort, for_each, find_if, count_if, any_of...), whose reference members are reached as the closure's call operators reach them; fn_*: a
# std::function built from a lambda that captures by reference, in a local that stays in its frame, its copies, its calls, and the
# must-reject cases (returned, stored in a global or an out parameter, passed to a callee, put in a container, a shared_ptr, a
# thread or a thrown exception, captured by another closure, used after a captured local ended, a call that invalidates a reference).
for src in tests/pathb-borrow/closures/*.cpp; do
  mine || continue
  NFCXX_PATHB_BORROW=1 scripts/pathb-dump.rb --ir "$src" > "$tmp/source.ir" 2>/dev/null
  want=$(sed -n 's,^// EXIT: ,,p' "$src"); pattern=$(sed -n 's,^// DIAG: ,,p' "$src")
  rc=0
  scripts/mrb.rb scripts/pathb-borrowck.rb --emitted-only --infer-summaries --infer-loan-ends $members_effects "$tmp/source.ir" > "$tmp/out" 2>&1 || rc=$?
  if [ "$rc" != "$want" ] || ! grep -Fq -- "${pattern:-ok: local lifetime checks passed}" "$tmp/out"; then
    echo "FAIL $src: expected exit $want, got $rc"
    grep -v '^inferred:' "$tmp/out"
    exit 1
  fi
  echo "ok   $src (closures that hold references)"
  pass=$((pass + 1))
done
# Closures that capture this (docs/notes/pathb-borrowck.md, "Captured this"): closures2/*.cpp, checked as closures/*.cpp are. this_*: a closure over
# the object of a member function ([this], or [&] / [=] naming a member) is a reference member bound to that object: accepted in the frame that
# owns the object (algorithms, a std::function that stays in the frame, a local call), refused when it could outlive the object (returned,
# stored in a member, a global, the heap, a container, an exception, a callee that may keep it) or when its writes meet what another argument reaches.
for src in tests/pathb-borrow/closures2/*.cpp; do
  mine || continue
  NFCXX_PATHB_BORROW=1 scripts/pathb-dump.rb --ir $(sed -n 's,^// FLAGS: ,,p' "$src") "$src" > "$tmp/source.ir" 2>/dev/null
  want=$(sed -n 's,^// EXIT: ,,p' "$src"); pattern=$(sed -n 's,^// DIAG: ,,p' "$src")
  rc=0
  scripts/mrb.rb scripts/pathb-borrowck.rb --emitted-only --infer-summaries --infer-loan-ends $members_effects "$tmp/source.ir" > "$tmp/out" 2>&1 || rc=$?
  if [ "$rc" != "$want" ] || ! grep -Fq -- "${pattern:-ok: local lifetime checks passed}" "$tmp/out"; then
    echo "FAIL $src: expected exit $want, got $rc"
    grep -v '^inferred:' "$tmp/out"
    exit 1
  fi
  # (user-system) is a header head the IR consumers ignore, as (system): the emitter and the optimizer accept IR that has it
  if grep -q "(user-system)" "$tmp/source.ir"; then
    scripts/mrb.rb scripts/pathb-qbe-emit.rb --no-prune "$tmp/source.ir" > /dev/null
    scripts/mrb.rb scripts/pathb-ir-opt.rb --inline "$tmp/source.ir" > /dev/null
  fi
  echo "ok   $src (closures over this)"
  pass=$((pass + 1))
done
# Constructor and destructor calls on an object with uninitialized members (docs/notes/pathb-borrowck.md, "Objects with uninitialized
# members"): uninit_members/*.cpp, lowered C++ checked as the gate checks it. ctor_init_member_ok has every member initialized and is
# accepted; ctor_uninit_member_refused leaves a scalar member alone, so its constructor and destructor summaries are `write` and the call
# is refused (it was a false `uninitialized` error). A read of a member that is left uninitialized stays an error in emitted/partial_struct_read_error.cpp
# and emitted/ctor_object_member_read_error.cpp.
for src in tests/pathb-borrow/uninit_members/*.cpp; do
  mine || continue
  NFCXX_PATHB_BORROW=1 scripts/pathb-dump.rb --ir "$src" > "$tmp/source.ir" 2>/dev/null
  want=$(sed -n 's,^// EXIT: ,,p' "$src"); pattern=$(sed -n 's,^// DIAG: ,,p' "$src")
  rc=0
  scripts/mrb.rb scripts/pathb-borrowck.rb --emitted-only --infer-summaries --infer-loan-ends $members_effects "$tmp/source.ir" > "$tmp/out" 2>&1 || rc=$?
  if [ "$rc" != "$want" ] || ! grep -Fq -- "${pattern:-ok: local lifetime checks passed}" "$tmp/out"; then
    echo "FAIL $src: expected exit $want, got $rc"
    grep -v '^inferred:' "$tmp/out"
    exit 1
  fi
  echo "ok   $src (uninitialized members)"
  pass=$((pass + 1))
done
# The work grows with the size of a function, not with its square.
ruby tests/pathb-borrow/scaling.rb || exit 1
pass=$((pass + 1))
echo "pass $pass fail 0 (part $SHARD of $SHARDS)"
