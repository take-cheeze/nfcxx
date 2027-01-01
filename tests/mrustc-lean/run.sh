#!/usr/bin/env bash
# Rust functions translated to Lean definitions (scripts/mrustc-to-lean.rb, docs/notes/mrustc-lean.md).
#
# A case NAME.rs with a NAME.proof.lean: the program is borrow-checked and translated, Lean checks the translation
# followed by the proof file (no error, no `sorry`, no axiom but Lean's own three), and what the `#eval` lines of
# the proof file print is what the Rust program prints, built and run through scripts/mrustc-monomir.sh.
# A case without one says what must happen: `// lean: error` (the borrow checker rejects it, nothing is written) or
# `// lean: ok` with `// left-out: FN` and `// kept: FN` lines.
#
# Needs scripts/setup-mrustc.sh and Lean (lean/lean-toolchain). Exit 77 (skip) without them.
cd "$(dirname "$0")/../.."
if [ ! -x build/mrustc/src/bin/mrustc ] || ! command -v lean >/dev/null 2>&1 || ! command -v lake >/dev/null 2>&1; then
  echo "SKIP tests/mrustc-lean: need mrustc (scripts/setup-mrustc.sh) and lean"
  exit 77
fi
(cd lean && lake build RustModel > /dev/null) || { echo "FAIL tests/mrustc-lean: lake build RustModel"; exit 1; }
# A translation imports lean/RustModel.
check() { (cd lean && lake env lean "$1"); }
tmp=$(mktemp -d); trap 'rm -rf "$tmp"' EXIT
pass=0; fail=0
bad() { echo "FAIL $1: $2"; ok=0; }
for src in tests/mrustc-lean/cases/*.rs; do
  name=$(basename "$src" .rs)
  ns=$(echo "$name" | sed 's/^./\U&/')
  proof="tests/mrustc-lean/cases/$name.proof.lean"
  ok=1
  scripts/mrustc-to-lean.rb "$src" -o "$tmp/$name.lean" --namespace "$ns" > "$tmp/$name.log" 2>&1; rc=$?
  if [ -f "$proof" ]; then
    if [ $rc != 0 ]; then
      bad "$name" "the translator exits $rc"; tail -5 "$tmp/$name.log" | sed 's/^/  /'
    else
      cat "$tmp/$name.lean" "$proof" > "$tmp/${name}_all.lean"
      # Every theorem of the proof file, for its axioms.
      sed -n 's/^theorem \([A-Za-z0-9_.]*\).*/#print axioms '"$ns"'.\1/p' "$proof" >> "$tmp/${name}_all.lean"
      check "$tmp/${name}_all.lean" > "$tmp/$name.check" 2>&1 || bad "$name" "Lean does not accept the translation and its proofs"
      if grep -q 'error\|sorry' "$tmp/$name.check"; then
        bad "$name" "an error or a sorry"; grep -m5 'error\|sorry' "$tmp/$name.check" | sed 's/^/  /'
      fi
      nthm=$(grep -c '^theorem ' "$proof")
      nax=$(grep -c "depends on axioms\|does not depend on any axioms" "$tmp/$name.check")
      [ "$nax" = "$nthm" ] || bad "$name" "$nthm theorems, $nax axiom reports"
      if grep 'depends on axioms' "$tmp/$name.check" | sed 's/propext\|Classical.choice\|Quot.sound//g' | grep -q 'axioms: \[[^], ]'; then
        bad "$name" "a proof rests on more than propext, Classical.choice and Quot.sound"
      fi
      # The values: Lean prints `some (10, 7)` where the program prints `10 7`.
      grep -v "axioms" "$tmp/$name.check" | sed 's/^some //; s/[(),]//g' > "$tmp/$name.lean.out"
      if ! scripts/mrustc-monomir.sh "$src" -o "$tmp/$name.bin" > "$tmp/$name.build" 2>&1; then
        bad "$name" "the Rust program does not build"; tail -5 "$tmp/$name.build" | sed 's/^/  /'
      else
        "$tmp/$name.bin" > "$tmp/$name.rust.out" 2>&1
        if ! diff "$tmp/$name.rust.out" "$tmp/$name.lean.out" > "$tmp/$name.diff"; then
          bad "$name" "the Rust program (<) and the Lean definitions (>) differ"; sed 's/^/  /' "$tmp/$name.diff"
        fi
        [ -s "$tmp/$name.rust.out" ] || bad "$name" "the Rust program prints nothing"
      fi
    fi
  else
    want=$(sed -n 's|^// lean: \([a-z]*\).*|\1|p' "$src" | head -1)
    case "$want" in
      error)
        [ $rc = 1 ] || bad "$name" "expected a borrow error (1), got $rc"
        [ ! -e "$tmp/$name.lean" ] || bad "$name" "a translation was written for a rejected program" ;;
      ok)
        [ $rc = 0 ] || bad "$name" "the translator exits $rc"
        while IFS= read -r f; do
          grep -q "^-- not translated: $f (" "$tmp/$name.lean" || bad "$name" "$f was not left out"
        done < <(sed -n 's|^// left-out: ||p' "$src")
        while IFS= read -r f; do
          grep -q "^def $f " "$tmp/$name.lean" || bad "$name" "$f was not written"
        done < <(sed -n 's|^// kept: ||p' "$src")
        check "$tmp/$name.lean" > "$tmp/$name.check" 2>&1 || bad "$name" "Lean does not accept the translation" ;;
      *) bad "$name" "no proof file and no // lean: line" ;;
    esac
  fi
  if [ $ok = 1 ]; then echo "ok   $name"; pass=$((pass + 1)); else fail=$((fail + 1)); fi
done
echo "tests/mrustc-lean: $pass passed, $fail failed"
[ $fail = 0 ] && [ $pass -gt 0 ]
