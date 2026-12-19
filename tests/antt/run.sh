#!/usr/bin/env bash
# AnTT side of nfcxx (antt/): the project must check with no cache and no hole, the slow kernel (antt-core) must recheck
# what the check wrote, and a project with a wrong proof must be refused. scripts/setup-antt.sh builds the checker; without it
# (build/antt/bin/antt, or antt on PATH) the run is skipped, not failed.
root=$(cd "$(dirname "$0")/../.." && pwd)
antt=$root/build/antt/bin/antt
core=$root/build/antt/bin/antt-core
[ -x "$antt" ] || { antt=$(command -v antt || true); core=$(command -v antt-core || true); }
if [ -z "$antt" ] || [ ! -d "$root/build/antt/lib" ]; then
  echo "SKIP tests/antt: antt is not built (scripts/setup-antt.sh)"
  exit 0
fi
fail=0
tmp=$(mktemp -d); trap 'rm -rf "$tmp"' EXIT

# 1. The project checks from source: no hole, no error, no axiom.
export ANTT_CACHE_DIR=$tmp/cache
if (cd "$root/antt" && "$antt" check src > "$tmp/check.log" 2>&1); then
  echo "ok: antt check src: $(grep -c 'declaration(s) admitted, 0 rejected, 0 with holes' "$tmp/check.log") modules, none rejected or holed"
else
  echo "FAIL tests/antt: antt check src"; cat "$tmp/check.log"; fail=1
fi

# 2. The slow kernel rechecks the core terms of the check, and shows the statement of the theorem it proved.
if [ -n "$core" ]; then
  for name in nfcxx.Poly.valid_sound nfcxx.Poly.commute nfcxx.Poly.hoist nfcxx.Poly.split_spec; do
    if ! "$core" --allow-native-ext nat --show "$name" "$ANTT_CACHE_DIR" > "$tmp/core.log" 2>&1 || ! grep -q 'axioms: none' "$tmp/core.log"; then
      echo "FAIL tests/antt: antt-core --show $name"; tail -5 "$tmp/core.log"; fail=1
    fi
  done
  echo "ok: antt-core rechecks valid_sound, commute, hoist and split_spec, no axioms"
fi

# 3. A wrong proof is refused: the claim that a swapped pair is valid, proved by refl.
mkdir -p "$tmp/bad"
cp -r "$root/antt/src" "$tmp/bad/src"
cp "$root/antt/antt-project.json" "$tmp/bad/"
sed -i "s#\.\./build/antt/lib#$root/build/antt/lib#g" "$tmp/bad/antt-project.json"
cat "$root/tests/antt/Bad.antt" >> "$tmp/bad/src/PolyExample.antt"
if (cd "$tmp/bad" && ANTT_CACHE_DIR=$tmp/cache-bad "$antt" check src > "$tmp/bad.log" 2>&1); then
  echo "FAIL tests/antt: a wrong proof was accepted"; fail=1
elif ! grep -q "PolyExample.antt:.*TypeMismatch" "$tmp/bad.log"; then
  echo "FAIL tests/antt: the wrong proof was refused, but not at its claim"; head -5 "$tmp/bad.log"; fail=1
else
  echo "ok: a wrong proof (a swapped pair claimed valid) is refused"
fi

# 4. The proved validator on the real traces of uopgen (scripts/uopgen/antt_trace.rb): its verdict is stated and proved by
# refl in a generated module, so `antt check` accepts the module only if `valid` gives that verdict. Where the Lean checker
# is built (lean/: lake build nfcxx_ir), `nfcxx_ir poly` must give the same verdict on the same file.
lean=$root/lean/.lake/build/bin/nfcxx_ir
agree=0
for case in ok:valid moved:invalid small:valid; do
  kind=${case%%:*}; want=${case##*:}
  ruby "$root/tests/antt/mktrace.rb" "$kind" "$tmp/$kind.txt" || { echo "FAIL tests/antt: trace $kind"; fail=1; continue; }
  rm -rf "$tmp/tr"; mkdir -p "$tmp/tr"
  cp -r "$root/antt/src" "$tmp/tr/src"
  sed "s#\.\./build/antt/lib#$root/build/antt/lib#g" "$root/antt/antt-project.json" > "$tmp/tr/antt-project.json"
  ruby "$root/scripts/uopgen/antt_trace.rb" --expect=$want "$tmp/$kind.txt" > "$tmp/tr/src/Trace.antt"
  echo "mod Trace" >> "$tmp/tr/src/Lib.antt"
  if (cd "$tmp/tr" && ANTT_CACHE_DIR=$tmp/cache-tr "$antt" check src > "$tmp/tr.log" 2>&1); then
    echo "ok: antt: the trace '$kind' is $want"
  else
    echo "FAIL tests/antt: the trace '$kind' is not $want for AnTT's valid"; tail -5 "$tmp/tr.log"; fail=1
  fi
  if [ -x "$lean" ]; then
    "$lean" poly "$tmp/$kind.txt" > /dev/null 2>&1 && got=valid || got=invalid
    if [ "$got" = "$want" ]; then agree=$((agree + 1)); else echo "FAIL tests/antt: Lean says $got on '$kind', AnTT says $want"; fail=1; fi
  fi
done
if [ -x "$lean" ]; then echo "ok: Lean and AnTT agree on $agree traces"; else echo "  (lean/.lake/build/bin/nfcxx_ir not built: the Lean side of the comparison is skipped)"; fi

# 5. Contracts in magic comments (scripts/antt-contracts.rb, docs/notes/antt-contracts.md): the samples in C++, Ruby and Haskell
# are accepted; an ill-typed clause is refused at its own source line; a clause outside a fn and an unclosed brace are refused.
c=$root/tests/antt/contracts
if ruby "$root/scripts/antt-contracts.rb" --check "$c/sample.cpp" "$c/sample.rb" "$c/sample.hs" > "$tmp/ct.log" 2>&1; then
  echo "ok: contracts: $(head -1 "$tmp/ct.log" | sed 's/antt-contracts: //')"
else
  echo "FAIL tests/antt: contracts samples"; cat "$tmp/ct.log"; fail=1
fi
if ruby "$root/scripts/antt-contracts.rb" --check "$c/bad.cpp" > "$tmp/ct.log" 2>&1; then
  echo "FAIL tests/antt: an ill-typed contract was accepted"; fail=1
elif grep -q "bad.cpp:7:" "$tmp/ct.log"; then
  echo "ok: contracts: an ill-typed clause is refused at bad.cpp:7"
else
  echo "FAIL tests/antt: the refusal does not name bad.cpp:7"; cat "$tmp/ct.log"; fail=1
fi
printf '//@ requires { 1 }\nint f();\n' > "$tmp/nofn.cpp"
printf '//@ fn f (n : N) : N\n//@ requires { n\nint f();\n' > "$tmp/open.cpp"
for f in nofn open; do
  if ruby "$root/scripts/antt-contracts.rb" --out="$tmp/ct-$f" "$tmp/$f.cpp" > /dev/null 2>&1; then
    echo "FAIL tests/antt: contracts: $f.cpp was accepted"; fail=1
  fi
done
echo "ok: contracts: a clause before any fn, and an unclosed brace, are refused"

# 6. One lowering (docs/notes/antt-contracts.md): the Path B back end carries the contracts of the magic comments into the IR,
# bound to the function defined below each (NFCXX_IR_CONTRACTS, scripts/antt-contracts.rb --ir). Needs build/pathb (scripts/setup-pathb.sh).
cpfe=${PATHB_CPFE:-$root/build/pathb/cmake/bin/cpfe}
if [ -x "$cpfe" ]; then
  (cd "$root" && ruby scripts/antt-contracts.rb --ir="$tmp/clamp.contracts" tests/antt/contracts/clamp.cpp tests/antt/contracts/unbound.cpp > /dev/null)
  if (cd "$root" && NFCXX_IR_CONTRACTS="$tmp/clamp.contracts" ruby scripts/pathb-dump.rb --ir tests/antt/contracts/clamp.cpp > "$tmp/with.ir" 2>"$tmp/with.err") &&
     (cd "$root" && NFCXX_IR_CONTRACTS="$tmp/clamp.contracts" ruby scripts/pathb-dump.rb --ir tests/antt/contracts/unbound.cpp > "$tmp/unbound.ir" 2>/dev/null) &&
     (cd "$root" && ruby scripts/pathb-dump.rb --ir tests/antt/contracts/clamp.cpp > "$tmp/without.ir" 2>/dev/null); then
    if grep -q '^(contract "_Z5clampjjj" (at "tests/antt/contracts/clamp.cpp" 8) (name "clamp")' "$tmp/with.ir" &&
       grep -q '^(contract "_Z5twicej" ' "$tmp/with.ir" &&
       grep -q '^(unsupported contract declared: no function is defined below' "$tmp/unbound.ir"; then
      echo "ok: the IR carries the contracts, bound to _Z5clampjjj and _Z5twicej; a contract with no body is reported"
    else
      echo "FAIL tests/antt: contracts in the IR"; grep -n "contract" "$tmp/with.ir" | cut -c1-160; fail=1
    fi
    if grep -q "contract" "$tmp/without.ir" || ! diff <(grep -v '^(contract\|^(unsupported contract' "$tmp/with.ir") "$tmp/without.ir" > /dev/null; then
      echo "FAIL tests/antt: the IR without NFCXX_IR_CONTRACTS differs, or the contracts changed the rest of it"; fail=1
    else
      echo "ok: without NFCXX_IR_CONTRACTS the IR is the same, and the contracts change nothing else"
    fi
  else
    echo "FAIL tests/antt: lowering clamp.cpp"; cat "$tmp/with.err"; fail=1
  fi
else
  echo "  (build/pathb not built: the contracts in the IR are skipped; scripts/setup-pathb.sh)"
fi

# 7. From the IR to a statement and a proof (docs/notes/antt-contracts.md): scripts/antt-ir.rb turns the IR of clamp.cpp, with the
# contracts that the lowering carried, into AnTT (the function as a term of antt/src/Ir.antt, the contract as a statement), and
# the hand-written proofs in tests/antt/contracts check against it: `clamp` keeps `lo <= hi => lo <= result` for every 32-bit
# argument, `twice` returns (2 * n) mod 2^32. A contract that is false of the IR, and a function outside the subset, are refused.
if [ -x "$cpfe" ]; then
  mkdir -p "$tmp/ir"
  (cd "$root" && NFCXX_IR_CONTRACTS="$tmp/clamp.contracts" ruby scripts/pathb-dump.rb --ir tests/antt/contracts/clamp.cpp > "$tmp/ir/clamp.ir" 2>/dev/null)
  if ruby "$root/scripts/antt-ir.rb" --check --recheck=nfcxx.ClampProof.clamp_proved,nfcxx.TwiceProof.twice_proved --proof="$c/ClampProof.antt" --proof="$c/TwiceProof.antt" "$tmp/ir/clamp.ir" > "$tmp/air.log" 2>&1; then
    echo "ok: the IR of clamp and twice keeps the contracts of the magic comments (proved against antt/src/Ir.antt)"
    grep "rechecked" "$tmp/air.log" | sed 's/^antt-ir: /    /' 
  else
    echo "FAIL tests/antt: antt-ir on clamp.cpp"; grep -v warning "$tmp/air.log" | head -20; fail=1
  fi
  # the contract of clamp made false: the proof of the true one no longer fits
  sed 's#^//@ ensures { lo ≤ result }#//@ ensures { result ≤ lo }#' "$c/clamp.cpp" > "$tmp/ir/clampf.cpp"
  (cd "$tmp/ir" && ruby "$root/scripts/antt-contracts.rb" --ir=clampf.contracts clampf.cpp > /dev/null &&
   NFCXX_IR_CONTRACTS="$tmp/ir/clampf.contracts" ruby "$root/scripts/pathb-dump.rb" --ir "$tmp/ir/clampf.cpp" > clampf.ir 2>/dev/null)
  sed 's/GenClamp/GenClampf/' "$c/ClampProof.antt" > "$tmp/ir/ClampProof.antt"
  if ruby "$root/scripts/antt-ir.rb" --check --proof="$tmp/ir/ClampProof.antt" "$tmp/ir/clampf.ir" > "$tmp/air2.log" 2>&1; then
    echo "FAIL tests/antt: the proof of a true contract was accepted for a false one"; fail=1
  elif grep -q "ClampProof.antt:.*\(TacticRefused\|TypeMismatch\)" "$tmp/air2.log"; then
    echo "ok: a contract that is false of the IR is refused (the proof of the true one does not fit)"
  else
    echo "FAIL tests/antt: the false contract was refused, but not at the proof"; grep -v warning "$tmp/air2.log" | head; fail=1
  fi
  # a function outside the subset (a signed parameter) is named, not skipped
  printf '//@ from Prim.Native.Nat use ℕ\n//@ fn neg (n : ℕ) : ℕ\nint neg(int n) { return -n; }\n' > "$tmp/ir/neg.cpp"
  (cd "$tmp/ir" && ruby "$root/scripts/antt-contracts.rb" --ir=neg.contracts neg.cpp > /dev/null &&
   NFCXX_IR_CONTRACTS="$tmp/ir/neg.contracts" ruby "$root/scripts/pathb-dump.rb" --ir "$tmp/ir/neg.cpp" > neg.ir 2>/dev/null)
  if ruby "$root/scripts/antt-ir.rb" --out="$tmp/ir/negp" "$tmp/ir/neg.ir" > "$tmp/air3.log" 2>&1; then
    echo "FAIL tests/antt: a signed function was accepted into the subset"; fail=1
  elif grep -q "is not in the subset" "$tmp/air3.log"; then
    echo "ok: a function outside the subset is refused with its reason ($(grep -o 'the type [^ ]* is not in the subset' "$tmp/air3.log" | head -1))"
  else
    echo "FAIL tests/antt: the refusal of neg.cpp does not say why"; cat "$tmp/air3.log"; fail=1
  fi
fi
# The loop of the semantics, from a hand-written IR with a contract.
if ruby "$root/scripts/antt-ir.rb" --check --proof="$c/SumLoopProof.antt" "$c/sum_loop.ir" > "$tmp/air4.log" 2>&1; then
  echo "ok: a loop with break and step, from IR text, runs to 55 in antt/src/Ir.antt and its contract is proved"
else
  echo "FAIL tests/antt: sum_loop.ir"; grep -v warning "$tmp/air4.log" | head; fail=1
fi

# 8. One command from the original source (scripts/antt-verify.rb): the C++ file names its proofs (`//@ proof`), and the verdict is
# "verified" only when every contract is bound to a function of the subset and has its theorem.
if [ -x "$cpfe" ]; then
  if ruby "$root/scripts/antt-verify.rb" "$c/clamp.cpp" > "$tmp/v1.log" 2>&1 && grep -q ": verified: 2 contract" "$tmp/v1.log"; then
    echo "ok: antt-verify: tests/antt/contracts/clamp.cpp is verified (clamp and twice, proofs rechecked by the slow kernel)"
  else
    echo "FAIL tests/antt: antt-verify clamp.cpp"; cat "$tmp/v1.log"; fail=1
  fi
  if ruby "$root/scripts/antt-verify.rb" "$c/unbound.cpp" > "$tmp/v2.log" 2>&1; then
    echo "FAIL tests/antt: a contract bound to no function was verified"; fail=1
  elif grep -q "contract declared: no function is defined below" "$tmp/v2.log"; then
    echo "ok: antt-verify refuses a contract that is bound to no function"
  else
    echo "FAIL tests/antt: unbound.cpp refused for another reason"; cat "$tmp/v2.log"; fail=1
  fi
  mkdir -p "$tmp/v3"; grep -v '^//@ proof' "$c/clamp.cpp" > "$tmp/v3/clamp.cpp"
  if ruby "$root/scripts/antt-verify.rb" "$tmp/v3/clamp.cpp" > "$tmp/v3.log" 2>&1; then
    echo "FAIL tests/antt: contracts with no proof were verified"; fail=1
  elif grep -q "contract clamp: no proof" "$tmp/v3.log" && grep -q "contract twice: no proof" "$tmp/v3.log"; then
    echo "ok: antt-verify refuses contracts that have no proof, naming each"
  else
    echo "FAIL tests/antt: the refusal does not name the contracts"; cat "$tmp/v3.log"; fail=1
  fi
fi

# 9. A second function of another shape, through the verification conditions (antt/src/Hoare.antt): max3, two branches in a row, is
# verified from its source; the same source with a false contract is refused at its proof.
if [ -x "$cpfe" ]; then
  if ruby "$root/scripts/antt-verify.rb" "$c/max3.cpp" > "$tmp/v4.log" 2>&1 && grep -q ": verified: 1 contract" "$tmp/v4.log"; then
    echo "ok: antt-verify: tests/antt/contracts/max3.cpp is verified (two branches in a row, four ways out)"
  else
    echo "FAIL tests/antt: antt-verify max3.cpp"; cat "$tmp/v4.log"; fail=1
  fi
  mkdir -p "$tmp/v5"; sed 's#^//@ ensures { c ≤ result }#//@ ensures { result ≤ a }#; s#^//@ proof Max3Proof.antt#//@ proof Max3Proof.antt#' "$c/max3.cpp" > "$tmp/v5/max3.cpp"; cp "$c/Max3Proof.antt" "$tmp/v5/"
  if ruby "$root/scripts/antt-verify.rb" "$tmp/v5/max3.cpp" > "$tmp/v5.log" 2>&1; then
    echo "FAIL tests/antt: a false contract of max3 was verified"; fail=1
  elif grep -q "Max3Proof.antt:.*\(TacticRefused\|TypeMismatch\)" "$tmp/v5.log"; then
    echo "ok: a false contract of max3 is refused at the proof"
  else
    echo "FAIL tests/antt: the false contract was refused, but not at the proof"; head -8 "$tmp/v5.log"; fail=1
  fi
fi

# 10. A loop through its invariant (antt/src/Hoare.antt): mul3 is verified from its source; a wrong invariant, and a false contract, are refused.
if [ -x "$cpfe" ]; then
  if ruby "$root/scripts/antt-verify.rb" "$c/mul3.cpp" > "$tmp/v6.log" 2>&1 && grep -q ": verified: 1 contract" "$tmp/v6.log"; then
    echo "ok: antt-verify: tests/antt/contracts/mul3.cpp is verified (a loop, through the invariant of its source: s = 3 * i, i <= n)"
  else
    echo "FAIL tests/antt: antt-verify mul3.cpp"; cat "$tmp/v6.log"; fail=1
  fi
  mkdir -p "$tmp/v7"; cp "$c/Mul3Proof.antt" "$tmp/v7/"
  sed 's#//@ invariant { (i ≤ n) × (s ≡ 3 \* i) }#//@ invariant { (i ≤ n) × (s ≡ 3 * i + 1) }#' "$c/mul3.cpp" > "$tmp/v7/mul3.cpp"
  if cmp -s "$c/mul3.cpp" "$tmp/v7/mul3.cpp"; then echo "FAIL tests/antt: the wrong invariant was not written"; fail=1
  elif ruby "$root/scripts/antt-verify.rb" "$tmp/v7/mul3.cpp" > "$tmp/v7.log" 2>&1; then
    echo "FAIL tests/antt: a wrong loop invariant was accepted"; fail=1
  elif grep -q "Mul3Proof.antt:.*\\(TacticRefused\\|TypeMismatch\\)" "$tmp/v7.log"; then
    echo "ok: a wrong loop invariant (written in the source) is refused at the proof"
  else
    echo "FAIL tests/antt: the wrong invariant was refused, but not at the proof"; head -8 "$tmp/v7.log"; fail=1
  fi
  mkdir -p "$tmp/v8"; sed 's#^//@ ensures { result ≡ 3 \* n }#//@ ensures { result ≡ 4 * n }#' "$c/mul3.cpp" > "$tmp/v8/mul3.cpp"; cp "$c/Mul3Proof.antt" "$tmp/v8/"
  if ruby "$root/scripts/antt-verify.rb" "$tmp/v8/mul3.cpp" > "$tmp/v8.log" 2>&1; then
    echo "FAIL tests/antt: a false contract of mul3 was verified"; fail=1
  elif grep -q "Mul3Proof.antt:.*\(TacticRefused\|TypeMismatch\)" "$tmp/v8.log"; then
    echo "ok: a false contract of a loop (result = 4 * n) is refused at the proof"
  else
    echo "FAIL tests/antt: the false contract was refused, but not at the proof"; head -8 "$tmp/v8.log"; fail=1
  fi
fi

# 11. The invariant clause in more detail: two accumulators and a local that the invariant does not mention (sum5); one invariant for
# each loop, in order (a function with a loop and no invariant, or the other way round, is refused by name).
if [ -x "$cpfe" ]; then
  if ruby "$root/scripts/antt-verify.rb" "$c/sum5.cpp" > "$tmp/v9.log" 2>&1 && grep -q ": verified: 1 contract" "$tmp/v9.log"; then
    echo "ok: antt-verify: tests/antt/contracts/sum5.cpp is verified (two accumulators and a cell the invariant does not name)"
  else
    echo "FAIL tests/antt: antt-verify sum5.cpp"; cat "$tmp/v9.log"; fail=1
  fi
  mkdir -p "$tmp/v10"; grep -v '//@ invariant' "$c/mul3.cpp" > "$tmp/v10/mul3.cpp"; cp "$c/Mul3Proof.antt" "$tmp/v10/"
  if ruby "$root/scripts/antt-verify.rb" "$tmp/v10/mul3.cpp" > "$tmp/v10.log" 2>&1; then
    echo "FAIL tests/antt: a loop with no invariant was verified"; fail=1
  elif grep -q "mul3_invs" "$tmp/v10.log"; then
    echo "ok: a proof by invariant of a loop with no invariant clause is refused (mul3_invs does not exist)"
  else
    echo "FAIL tests/antt: the missing invariant was refused, but not by name"; head -6 "$tmp/v10.log"; fail=1
  fi
  mkdir -p "$tmp/v11"; sed 's#//@ invariant { (i ≤ n) × (s ≡ 3 \* i) }#//@ invariant { (i ≤ n) × (s ≡ 3 * i) }\n  //@ invariant { i ≤ n }#' "$c/mul3.cpp" > "$tmp/v11/mul3.cpp"; cp "$c/Mul3Proof.antt" "$tmp/v11/"
  if ruby "$root/scripts/antt-verify.rb" "$tmp/v11/mul3.cpp" > "$tmp/v11.log" 2>&1; then
    echo "FAIL tests/antt: two invariants for one loop were verified"; fail=1
  elif grep -q "the function has 1 loop(s) and the contract 2 .invariant. clause(s)" "$tmp/v11.log"; then
    echo "ok: more invariant clauses than loops are refused, with the count"
  else
    echo "FAIL tests/antt: the extra invariant was refused, but not by count"; head -6 "$tmp/v11.log"; fail=1
  fi
fi

# 12. The semantics of antt/src/Ir.antt against the Lean one, on the same IR (tests/antt/lean_diff.rb): needs the Lean checker.
if [ -x "$lean" ] && [ -x "$cpfe" ]; then
  if ruby "$root/tests/antt/lean_diff.rb" "$lean" > "$tmp/ld.log" 2>&1; then
    echo "ok: $(tail -1 "$tmp/ld.log" | sed 's/^lean_diff: //')"
  else
    echo "FAIL tests/antt: the semantics of Ir.antt and of Lean differ"; tail -12 "$tmp/ld.log"; fail=1
  fi
  # the IR with its contract forms goes through the Lean checker too (an unknown top-level form is kept as it is)
  if "$lean" check "$tmp/ir/clamp.ir" > "$tmp/lc.log" 2>&1 && "$lean" roundtrip "$tmp/ir/clamp.ir" >> "$tmp/lc.log" 2>&1 && grep -q "2 other forms" "$tmp/lc.log"; then
    echo "ok: nfcxx_ir check and roundtrip accept the IR of clamp.cpp with its contract forms"
  else
    echo "FAIL tests/antt: the Lean checker on an IR with contract forms"; cat "$tmp/lc.log"; fail=1
  fi
else
  echo "  (the Lean checker or build/pathb is not built: the comparison of the two semantics is skipped)"
fi
exit $fail
