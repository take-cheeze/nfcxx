#!/usr/bin/env bash
# Path B e-graph pass regression (docs/notes/pathb-egraph.md, scripts/pathb-egraph.rb). Exits nonzero on any failure.
#  1. Goldens: every function of tests/pathb-ir/*.ir is converted (pathb-ssa.rb's own verification), optimized, and
#     the result is printed, parsed and verified again; a small-budget variant is verified too.
#  2. Cases: tests/pathb-ssa/cases/*.ir and tests/pathb-egraph/cases/*.ir are optimized and verified; with a .args
#     file, `main` runs in the interpreter (original, optimized and small-budget forms) on the .args inputs and on 50
#     random inputs, and the results must be equal (and equal to the expected values). The redundancy case must lose lets.
#  3. The command line: `pathb-ssa.rb` output piped through `pathb-egraph.rb`, then `--check` on the result (the
#     redundancy case, the switch-in-loop case, abi_struct and float_neg_switch, a golden with switch functions).
cd "$(dirname "$0")/../.." || exit 1
fail=0
tmp=$(mktemp -d) || exit 1
trap 'rm -rf "$tmp"' EXIT

# The converter of the command-line check: its native mrbbc build when one is built and fresh (scripts/mrb.rb --which; the
# runtime settings meant for programs under test are not its), else CRuby.
pathb_ssa_exe=$(ruby scripts/mrb.rb --which scripts/pathb-ssa.rb) || exit 1
pathb_ssa() {
  if [ -n "$pathb_ssa_exe" ]; then
    env -u MRBBC_GC_THRESHOLD -u MRBBC_GC_STATS "$pathb_ssa_exe" "$@"
  else
    ruby scripts/pathb-ssa.rb "$@"
  fi
}

ruby tests/pathb-egraph/check.rb goldens tests/pathb-ir/*.ir || fail=1
ruby tests/pathb-egraph/check.rb cases tests/pathb-ssa/cases/*.ir tests/pathb-egraph/cases/*.ir || fail=1

for f in tests/pathb-egraph/cases/redundant.ir tests/pathb-egraph/cases/switch_loop.ir tests/pathb-ir/abi_struct.ir tests/pathb-ir/float_neg_switch.ir; do
  name=$(basename "$f" .ir)
  if ! pathb_ssa "$f" > "$tmp/$name.ssa" 2> "$tmp/$name.err"; then
    echo "FAIL cli pathb-ssa $f"; cat "$tmp/$name.err"; fail=1; continue
  fi
  if ! ruby scripts/pathb-egraph.rb --stats "$tmp/$name.ssa" > "$tmp/$name.opt" 2> "$tmp/$name.stats"; then
    echo "FAIL cli pathb-egraph $f"; cat "$tmp/$name.stats"; fail=1; continue
  fi
  if ! ruby scripts/pathb-egraph.rb --check "$tmp/$name.opt" > /dev/null 2>&1; then
    echo "FAIL cli --check of the optimized $f"; fail=1; continue
  fi
  echo "ok   cli $name: $(cat "$tmp/$name.stats" | sed 's/^pathb-egraph: //')"
done

# A block that merges values of the blocks before it makes the table of nodes again (Optimizer#rebuild), and the constants must
# stay in it: without them every iteration adds them anew, until the limit of iterations cuts the block and folds are missed.
f=tests/pathb-egraph/cases/rebuild_keeps_consts.ir
if pathb_ssa "$f" > "$tmp/consts.ssa" 2> /dev/null && ruby scripts/pathb-egraph.rb --stats "$tmp/consts.ssa" 2>&1 > /dev/null |
     grep -q 'e-nodes 115 + 9 added, 14 iterations, .* cut by iterations 0,'; then
  echo "ok   rebuild_keeps_consts: no constant is added twice"
else
  echo "FAIL rebuild_keeps_consts: $(ruby scripts/pathb-egraph.rb --stats "$tmp/consts.ssa" 2>&1 > /dev/null)"; fail=1
fi

# A chain of blocks deep in the dominator tree: the walk over it must not recurse, or the interpreter's stack is too small. (A real one is
# thousands of blocks; a quarter of the usual stack shows it with 900.)
ruby -e 'n = 900
puts "(ir-module \"t.cpp\" (layout (short 2) (int 4) (long 8) (long_long 8) (pointer 8) (float 4) (double 8) (long_double 16)))"
puts "(function \"main\"\n  (ret int)\n  (params (param %0 \"a\" int))"
n.times { |i| puts "  (let %#{2 * i + 1} bool (eq int %0 (const int #{i})))\n  (if %#{2 * i + 1} (then (return (const int #{i * 2}))))" }
puts "  (return %0))"' > "$tmp/deep.ir"
if pathb_ssa "$tmp/deep.ir" > "$tmp/deep.ssa" 2> "$tmp/deep.err" && RUBY_THREAD_VM_STACK_SIZE=262144 ruby scripts/pathb-egraph.rb "$tmp/deep.ssa" > "$tmp/deep.opt" 2>> "$tmp/deep.err" &&
   ruby scripts/pathb-egraph.rb --check "$tmp/deep.opt" > /dev/null 2>> "$tmp/deep.err"; then
  echo "ok   deep: a dominator tree of 900 levels"
else
  echo "FAIL deep: $(head -c 300 "$tmp/deep.err")"; fail=1
fi

exit $fail
