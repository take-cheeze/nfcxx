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
echo "ok   probes"
