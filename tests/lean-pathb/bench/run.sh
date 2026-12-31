#!/usr/bin/env bash
# Representative lean-pathb benchmarks (tree, list, acc in Real.lean) against Lean AOT on the same source.
# Needs the Lean toolchain (elan; lean-toolchain pins it) and `lake build LeanPathB` in lean/. Not part of CI.
# Output per program: the outputs must agree, then best-of-5 wall-clock for each.
set -u
src="$(cd "$(dirname "$0")" && pwd)"
root="$(cd "$src/../../.." && pwd)"
work=${TMPDIR:-/tmp}/lean-bench-$$
trap 'rm -rf "$work"' EXIT
mkdir -p "$work" || exit 1
cp "$src/Real.lean" "$work/" && cd "$work" || exit 1
command -v lean >/dev/null || { echo "SKIP bench: need lean (elan)"; exit 77; }
LEAN_PATH_LIB="$root/lean/.lake/build/lib/lean"
# 1. the LCNF dumps (the exporter runs inside a file that imports LeanPathB)
LEAN_PATH="$LEAN_PATH_LIB" lean Real.lean >/dev/null 2>&1 || { echo "FAIL: exporter run"; exit 1; }  # writes tree/list/acc.lcnf here
# lower_module needs the lowering tool built once (outside the loop)
c++ -std=c++17 -O2 -o "$work/lean_lower" "$root/tools/lean/lean_lower.cpp" "$root/tools/lean/lean_lower_main.cpp" || exit 1
# 2. Lean's own AOT binaries from the same source (no exporter import)
grep -v "^import LeanPathB\|^open LeanPathB\|^#eval" Real.lean > RealAOT.lean
LEAN_PATH="$LEAN_PATH_LIB" lean RealAOT.lean -c aot.c || { echo "FAIL: aot C"; exit 1; }
tc=$(lean --print-prefix)
cc -O2 -DNDEBUG -o "$work/aot" "$work/aot.c" -I"$tc/include" -L"$tc/lib/lean" -lleanshared -Wl,-rpath,"$tc/lib/lean" -lpthread -lm || exit 1
fail=0
qbe=${QBE:-$(ruby "$root/scripts/pathb-cg.rb")} || exit 1
for w in tree list acc; do
  # ours: the lowering of the dump (the same build recipe as the lower/run.sh suite)
  lcnf="$work/$w.lcnf"
  [ -f "$lcnf" ] || { echo "FAIL: $w.lcnf missing"; fail=1; continue; }
  "$work/lean_lower" "$lcnf" > "$work/$w.ir" || { echo "FAIL: lower $w"; fail=1; continue; }
  ruby_bin=${RUBY:-ruby}; ruby_yjit=""
  yjit_check='exit(defined?(RubyVM::YJIT) && RubyVM::YJIT.enabled? ? 0 : 1)'
  if ! "$ruby_bin" --yjit -e "$yjit_check" 2>/dev/null; then
    for r in /nix/store/*-ruby-4.*/bin/ruby /nix/store/*-ruby-3.*/bin/ruby; do
      [ -x "$r" ] && "$r" --yjit -e "$yjit_check" 2>/dev/null && { ruby_bin=$r; break; }
    done
  fi
  "$ruby_bin" --yjit -e "$yjit_check" 2>/dev/null && ruby_yjit="--yjit"
  "$ruby_bin" $ruby_yjit "$root/scripts/pathb-qbe-emit.rb" --inline-copies "$work/$w.ir" > "$work/$w.ssa" && \
    "$qbe" "$work/$w.ssa" > "$work/$w.s" && \
    cc -O2 -c -DLEANRT_HAVE_GMP -o "$work/leanrt.o" "$root/tests/lean-pathb/runtime/leanrt.c" && \
    cc -O2 -pthread -DLEANRT_HAVE_GMP -c -o "$work/driver.o" "$root/tests/lean-pathb/runtime/driver.c" && \
    cc -rdynamic -o "$work/$w.bin" "$work/$w.s" "$work/leanrt.o" "$work/driver.o" -lgmp -ldl -pthread -lm || { echo "FAIL: build $w"; fail=1; continue; }
  a=$( (ulimit -s unlimited; "$work/aot" "$w") 2>&1 )
  o=$("$work/$w.bin" 2>&1)
  [ "$a" = "$o" ] || { echo "FAIL $w: ours [$o] vs AOT [$a]"; fail=1; continue; }
  best_a=999999; best_o=999999
  for _ in 1 2 3 4 5; do
    s=$(date +%s%N); (ulimit -s unlimited; "$work/aot" "$w" >/dev/null 2>&1); e=$(date +%s%N); t=$(( (e - s) / 1000000 )); [ $t -lt $best_a ] && best_a=$t
    s=$(date +%s%N); "$work/$w.bin" >/dev/null 2>&1; e=$(date +%s%N); t=$(( (e - s) / 1000000 )); [ $t -lt $best_o ] && best_o=$t
  done
  echo "$w: outputs match; AOT ${best_a} ms, ours ${best_o} ms"
done
exit $fail
