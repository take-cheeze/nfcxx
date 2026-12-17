#!/usr/bin/env bash
# The contrastive probe harness (tools/probes/probe.rb, docs/notes/probes.md): every probe must build, run, and leave the
# same live-out state in both variants (the control that makes a comparison meaningful), and the one case whose answer
# does not depend on the machine must come out the same way: f1 (a dependence chain of depth 5 against a tree of depth 3)
# has B faster. Short runs, so timing noise rules out a tight check: f1 needs only B/A < 0.9. x86-64 Linux only.
cd "$(dirname "$0")/../.."
if [ "$(uname -s)" != Linux ] || [ "$(uname -m)" != x86_64 ]; then
  echo "tests/probes: skipped (x86-64 Linux only)"; exit 0
fi
out=$(ruby tools/probes/probe.rb --no-mca --iters=1000000 --reps=5 2>&1) || { echo "FAIL: probe.rb"; echo "$out"; exit 1; }
echo "$out"
n=$(echo "$out" | grep -cE '^(f[1-5]|x1) ')
[ "$n" -eq 6 ] || { echo "FAIL: expected 6 probe rows, got $n"; exit 1; }
echo "$out" | grep -q 'comparison is void' && { echo "FAIL: a probe's variants disagree"; exit 1; }
ratio=$(echo "$out" | awk '$1=="f1"{print $4}')
awk -v r="$ratio" 'BEGIN{exit !(r < 0.9)}' || { echo "FAIL: f1 B/A = $ratio, expected < 0.9"; exit 1; }
# compiler mode: the asm scanner finds exactly the forms in tests/probes/asm/forms.s (one chain of 5, not the tree; four
# merging conversions: one each open, chained, renamed, zeroed; the sqrtsd that reads its own result is not one)
row=$(ruby tools/probes/probe.rb --compile tests/probes/asm/forms.s | awk '$1=="tests/probes/asm/forms.s"{print $2,$3,$4,$5,$6,$7}')
[ "$row" = "1 4 1 1 1 1" ] || { echo "FAIL: --compile on forms.s gave '$row', expected '1 4 1 1 1 1'"; exit 1; }
# and a real compile: the host compiler on a source with a conversion must yield a row without a crash
echo 'double f(int i, double x) { return (double)i + x; }' > "${TMPDIR:-/tmp}/probes-cc-$$.cpp"
ruby tools/probes/probe.rb --compile "${TMPDIR:-/tmp}/probes-cc-$$.cpp" | grep -q '^total' || { rm -f "${TMPDIR:-/tmp}/probes-cc-$$.cpp"; echo "FAIL: --compile on a C++ file"; exit 1; }
rm -f "${TMPDIR:-/tmp}/probes-cc-$$.cpp"
echo "ok   probes"
