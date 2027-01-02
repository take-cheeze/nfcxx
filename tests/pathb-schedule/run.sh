#!/bin/bash
# Instruction scheduling (tools/pathb-cg/opt.cpp's schedule): independent work floats above
# a long-latency one. sched.ssa's load is independent of the div that follows the mul, so
# scheduling hoists the load above the idivq; --no-schedule keeps the written order.
#
#   bash tests/pathb-schedule/run.sh
set -u
here=$(cd "$(dirname "$0")" && pwd -P)
repo=$(cd "$here/../.." && pwd -P)
pass=0; fail=0
check() { if [ "$2" = 0 ]; then pass=$((pass + 1)); else fail=$((fail + 1)); echo "FAIL $1"; fi; }
cg=$repo/build/pathb-cg/pathb-cg
[ -x "$cg" ] || ruby "$repo/scripts/pathb-cg.rb" --quiet || { echo "SKIP: cannot build pathb-cg"; exit 0; }
work=$(mktemp -d); trap 'rm -rf "$work"' EXIT
"$cg" -t amd64_sysv -o "$work/sched.s" "$here/sched.ssa"; check "sched compiles" $?
awk '/^f:/,/retq/ { if ($0 ~ /\(%rdx\)/) load=1; if ($1 ~ /idivq/) { print (load ? "before" : "after"); exit } }' "$work/sched.s" | grep -q before
check "load hoisted above idivq" $?
cc -c "$work/sched.s" -o "$work/sched.o" && cc "$here/sched-main.c" "$work/sched.o" -o "$work/sched-test" && "$work/sched-test"
check "scheduled computes right" $?
"$cg" -t amd64_sysv --no-schedule -o "$work/nosched.s" "$here/sched.ssa"; check "--no-schedule compiles" $?
awk '/^f:/,/retq/ { if ($0 ~ /\(%rdx\)/) load=1; if ($1 ~ /idivq/) { print (load ? "before" : "after"); exit } }' "$work/nosched.s" | grep -q after
check "--no-schedule keeps the load after idivq" $?
cc -c "$work/nosched.s" -o "$work/nosched.o" && cc "$here/sched-main.c" "$work/nosched.o" -o "$work/nosched-test" && "$work/nosched-test"
check "--no-schedule computes right" $?
echo "pathb-schedule: $pass passed, $fail failed"
[ "$fail" = 0 ]
