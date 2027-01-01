#!/usr/bin/env bash
# Borrow-checked Path B IR as Lean definitions (scripts/pathb-to-lean.rb, docs/notes/pathb-lean.md), from C++ and from
# Rust. Each case is NAME.cpp or NAME.rs:
#   err_*          the checker rejects the program and nothing is written
#   NAME.calls     (C++) the definitions give, by #eval, what the program built by the host compiler prints
#   NAME.proof.lean  theorems about the translation check (no error, no `sorry`, no axiom but Lean's own three); for
#                  Rust, what its `#eval` lines print is also what the program built by mrustc prints
#   NAME.names     these functions are left out of the translation; without it, none is (but Rust's `main`)
# Needs scripts/setup-pathb.sh and Lean (lake); the Rust cases scripts/setup-mrustc.sh too. Exit 77 (skip) without.
cd "$(dirname "$0")/../.."
cpp=1; rust=1
[ -x build/pathb/cmake/bin/cpfe ] || cpp=0
[ -x build/mrustc/src/bin/mrustc ] || rust=0
if [ $cpp$rust = 00 ] || ! command -v lake >/dev/null; then
  echo "SKIP tests/pathb-lean: need Lean, and scripts/setup-pathb.sh or scripts/setup-mrustc.sh"
  exit 77
fi
(cd lean && lake build RustModel >/dev/null) || { echo "FAIL tests/pathb-lean: lean/RustModel"; exit 1; }
tmp=$(mktemp -d); trap 'rm -rf "$tmp"' EXIT
pass=0; fail=0; skip=0
bad() { echo "FAIL $name: $1"; ok=0; }
check() { (cd lean && lake env lean "$1"); }
# Lean's #eval output as the programs print it.
plain() { grep -v "axioms\|^$tmp\|^Hint\|^Note\|^  \[\|^$\|^The binding" "$1" | sed 's/^some //; s/[(),]//g; s/^true$/1/; s/^false$/0/'; }

for src in tests/pathb-lean/cases/*.cpp tests/pathb-lean/cases/*.rs; do
  lang=${src##*.}; base=${src%.*}; name=$(basename "$base"); ok=1
  if { [ "$lang" = cpp ] && [ $cpp = 0 ]; } || { [ "$lang" = rs ] && [ $rust = 0 ]; }; then skip=$((skip + 1)); continue; fi
  ns=$(echo "$name" | sed 's/^./\U&/'); out="$tmp/$name.lean"
  scripts/pathb-to-lean.rb "$src" -o "$out" --namespace "$ns" > "$tmp/$name.log" 2>&1; rc=$?
  case "$name" in
    err_*)
      [ $rc = 1 ] || [ $rc = 3 ] || bad "expected a refusal of the checker (1 or 3), got $rc"
      [ ! -e "$out" ] || bad "a translation was written for a rejected program" ;;
    *)
      if [ $rc != 0 ]; then
        bad "the translator exits $rc"; tail -5 "$tmp/$name.log" | sed 's/^/  /'
      else
        if [ -f "$base.names" ]; then
          for f in $(cat "$base.names"); do
            grep -q "^-- not translated: $f (" "$out" || bad "$f was not left out"
          done
        elif grep '^-- not translated' "$out" | grep -v "^-- not translated: main ("; then
          bad "functions left out"
        fi
        cp "$out" "$tmp/$name.defs"
        all="$tmp/${name}_all.lean"; cp "$out" "$all"
        if [ -f "$base.proof.lean" ]; then
          cat "$base.proof.lean" >> "$all"
          sed -n 's/^theorem \([A-Za-z0-9_.]*\).*/#print axioms '"$ns"'.\1/p;s/^@\[rust_spec\] theorem \([A-Za-z0-9_.]*\).*/#print axioms '"$ns"'.\1/p' "$base.proof.lean" >> "$all"
        fi
        check "$all" > "$tmp/$name.check" 2>&1 || bad "Lean does not accept the translation and its proofs"
        if grep -q 'error\|sorry' "$tmp/$name.check"; then bad "an error or a sorry"; grep -A4 'error\|sorry' "$tmp/$name.check" | head -20; fi
        if grep 'depends on axioms' "$tmp/$name.check" | sed 's/propext\|Classical.choice\|Quot.sound//g' | grep -q 'axioms: \[[^], ]'; then
          bad "a proof rests on more than propext, Classical.choice and Quot.sound"
        fi
        if [ "$lang" = rs ] && [ -f "$base.proof.lean" ]; then
          plain "$tmp/$name.check" > "$tmp/$name.lean.out"
          if ! scripts/mrustc-monomir.sh "$src" -o "$tmp/$name.bin" > "$tmp/$name.build" 2>&1; then
            bad "the Rust program does not build"; tail -5 "$tmp/$name.build"
          elif ! diff <("$tmp/$name.bin") "$tmp/$name.lean.out" > "$tmp/$name.diff"; then
            bad "the Rust program (<) and the definitions (>) differ"; head -20 "$tmp/$name.diff"
          fi
        fi
        if [ -f "$base.calls" ]; then
          { cat "$src"; echo '#include <cstdio>'; echo 'int main() {'
            while read -r f args; do
              printf '  std::printf("%%lld\\n", static_cast<long long>(%s(%s)));\n' "$f" "${args// /, }"
            done < "$base.calls"
            echo '}'; } > "$tmp/$name.cpp"
          { cat "$tmp/$name.defs"
            while read -r f args; do
              printf '#eval %s.%s' "$ns" "$f"; for a in $args; do case $a in -*) printf ' (%s)' "$a" ;; *) printf ' %s' "$a" ;; esac; done; echo
            done < "$base.calls"; } > "$tmp/${name}_eval.lean"
          if ${CXX:-g++} -std=c++20 -w -o "$tmp/$name.bin" "$tmp/$name.cpp" && "$tmp/$name.bin" > "$tmp/$name.native" &&
             check "$tmp/${name}_eval.lean" > "$tmp/$name.eval" 2>&1; then
            plain "$tmp/$name.eval" > "$tmp/$name.lean.out"
            diff "$tmp/$name.native" "$tmp/$name.lean.out" > "$tmp/$name.diff" ||
              { bad "Lean and the compiled program differ"; head -20 "$tmp/$name.diff"; }
          else
            bad "the calls did not run"; head -20 "$tmp/$name.eval"
          fi
        fi
      fi ;;
  esac
  if [ $ok = 1 ]; then echo "ok   $name"; pass=$((pass + 1)); else fail=$((fail + 1)); fi
done
echo "tests/pathb-lean: $pass passed, $fail failed, $skip skipped"
[ $fail = 0 ] && [ $pass -gt 0 ]
