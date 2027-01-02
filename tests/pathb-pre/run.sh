#!/bin/bash
# Partial redundancy elimination (tools/pathb-cg/opt.cpp's pre): a pure computation made in
# every predecessor of a join, whose operands dominate the join and whose results are used
# only in the join or blocks it dominates, is made once at the top of the join. joiner has
# one imulq; armuse keeps two, since the left arm uses its mul before the join.
#
#   bash tests/pathb-pre/run.sh
set -u
here=$(cd "$(dirname "$0")" && pwd -P)
repo=$(cd "$here/../.." && pwd -P)
pass=0; fail=0
check() { if [ "$2" = 0 ]; then pass=$((pass + 1)); else fail=$((fail + 1)); echo "FAIL $1"; fi; }
cg=$repo/build/pathb-cg/pathb-cg
[ -x "$cg" ] || ruby "$repo/scripts/pathb-cg.rb" --quiet || { echo "SKIP: cannot build pathb-cg"; exit 0; }
work=$(mktemp -d); trap 'rm -rf "$work"' EXIT
"$cg" -t amd64_sysv -o "$work/pre.s" "$here/pre.ssa"; check "pre compiles" $?
awk '/^joiner:/,/^\.size joiner/ { if ($1 ~ /imulq/) n++ } END { exit !(n == 1) }' "$work/pre.s"
check "joiner computes a*b once" $?
awk '/^armuse:/,/^\.size armuse/ { if ($1 ~ /imulq/) n++ } END { exit !(n == 2) }' "$work/pre.s"
check "armuse keeps its two muls" $?
cc -c "$work/pre.s" -o "$work/pre.o" && cc "$here/pre-main.c" "$work/pre.o" -o "$work/pre-test" && "$work/pre-test"
check "PRE computes right" $?
echo "pathb-pre: $pass passed, $fail failed"
[ "$fail" = 0 ]
