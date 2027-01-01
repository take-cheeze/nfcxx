#!/usr/bin/env bash
# C++ functions as Lean definitions (scripts/cpp-to-lean.rb, docs/notes/cpp-lean.md). For each case:
#   *.calls      the translation gives, by #eval, what the program compiled by the host C++ compiler prints
#   *.proof.lean theorems about the translation check
#   *.names      these functions are left out of the translation
# Needs scripts/setup-pathb.sh and Lean (lake). Exit 77 (skip) without them.
cd "$(dirname "$0")/../.."
if [ ! -x build/pathb/cmake/bin/cpfe ] || ! command -v lake >/dev/null; then
  echo "SKIP tests/cpp-lean: need scripts/setup-pathb.sh and Lean"
  exit 77
fi
(cd lean && lake build RustModel >/dev/null) || { echo "FAIL tests/cpp-lean: lean/RustModel"; exit 1; }
tmp=$(mktemp -d); trap 'rm -rf "$tmp"' EXIT
pass=0; fail=0
for src in tests/cpp-lean/cases/*.cpp; do
  base=${src%.cpp}; name=$(basename "$base")
  out="$tmp/$name.lean"; ok=1
  if ! scripts/cpp-to-lean.rb "$src" -o "$out" 2>"$tmp/$name.log"; then
    echo "FAIL $name: not translated"; cat "$tmp/$name.log"; fail=$((fail + 1)); continue
  fi
  ns=$(sed -n 's/^namespace //p' "$out")
  if [ -f "$base.names" ]; then
    for f in $(cat "$base.names"); do
      grep -q "^-- not translated: $f (" "$out" || { echo "FAIL $name: $f was not left out"; ok=0; }
    done
  elif grep '^-- not translated' "$out"; then
    echo "FAIL $name: functions left out"; ok=0
  fi
  cp "$out" "$tmp/$name.defs"
  if [ -f "$base.proof.lean" ]; then cat "$base.proof.lean" >> "$out"; fi
  if ! (cd lean && lake env lean "$out") > "$tmp/$name.check" 2>&1 || grep -q "^$out.*error\|sorry" "$tmp/$name.check"; then
    echo "FAIL $name: Lean"; grep -A8 "error\|sorry" "$tmp/$name.check" | head -20; ok=0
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
       (cd lean && lake env lean "$tmp/${name}_eval.lean") > "$tmp/$name.eval" 2>&1; then
      grep -v "^$tmp\|^Hint\|^Note\|^  \[\|^$\|^The binding" "$tmp/$name.eval" | sed 's/^true$/1/; s/^false$/0/' > "$tmp/$name.lean.out"
      if ! diff "$tmp/$name.native" "$tmp/$name.lean.out" > "$tmp/$name.diff"; then
        echo "FAIL $name: Lean and the compiled program differ"; head -20 "$tmp/$name.diff"; ok=0
      fi
    else
      echo "FAIL $name: the calls did not run"; head -20 "$tmp/$name.eval"; ok=0
    fi
  fi
  if [ $ok = 1 ]; then echo "ok   $name"; pass=$((pass + 1)); else fail=$((fail + 1)); fi
done
echo "tests/cpp-lean: $pass passed, $fail failed"
[ "$fail" = 0 ]
