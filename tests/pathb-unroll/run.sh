#!/bin/bash
# The scalar pointer-end unroll of tools/pathb-cg (opt.cpp): --unroll=N / --no-unroll, and the
# -O levels / -funroll= of scripts/pathb-cc.rb that set it (docs/notes/o3-gaps.md, item 2).
# cases/loop-end.ssa's $sum is an ivsr loop that unrolls 4x by default; the unrolled body has the
# leaq 3(%rdi, ...) step of the last copy.
#
#   bash tests/pathb-unroll/run.sh
set -u
here=$(cd "$(dirname "$0")" && pwd -P)
repo=$(cd "$here/../.." && pwd -P)
pass=0; fail=0
check() { if [ "$2" = 0 ]; then pass=$((pass + 1)); else fail=$((fail + 1)); echo "FAIL $1"; fi; }
cg=$repo/build/pathb-cg/pathb-cg
[ -x "$cg" ] || ruby "$repo/scripts/pathb-cg.rb" --quiet || { echo "SKIP: cannot build pathb-cg"; exit 0; }
work=$(mktemp -d); trap 'rm -rf "$work"' EXIT
"$cg" -t amd64_sysv -o "$work/u4.s" "$repo/tests/pathb-cg/cases/loop-end.ssa"; check "default compiles" $?
grep -q 'leaq 3(%rdi' "$work/u4.s"; check "default is 4x unrolled" $?
"$cg" -t amd64_sysv --no-unroll -o "$work/u0.s" "$repo/tests/pathb-cg/cases/loop-end.ssa"; check "--no-unroll compiles" $?
! grep -q 'leaq 3(%rdi' "$work/u0.s"; check "--no-unroll is not unrolled" $?
"$cg" -t amd64_sysv --unroll=2 -o "$work/u2.s" "$repo/tests/pathb-cg/cases/loop-end.ssa"; check "--unroll=2 compiles" $?
grep -q 'leaq 1(%rdi' "$work/u2.s" && ! grep -q 'leaq 3(%rdi' "$work/u2.s"; check "--unroll=2 is 2x unrolled" $?
"$cg" -t amd64_sysv --unroll=3 -o "$work/bad.s" "$repo/tests/pathb-cg/cases/loop-end.ssa" 2>"$work/err"; [ $? != 0 ] && grep -q 'power of two' "$work/err"
check "--unroll=3 refused" $?
# A counter loop that ivsr cannot turn into a pointer-end one (non-affine body) unrolls too:
# 4 copies in the unrolled block, one in the remainder; n from -3 to 17 all compute right.
"$cg" -t amd64_sysv -o "$work/c4.s" "$here/counter.ssa"; check "counter loop compiles" $?
[ "$(grep -c 'imulq' "$work/c4.s")" = 5 ]; check "counter loop is 4x unrolled plus remainder" $?
cc -c "$work/c4.s" -o "$work/c4.o" && cc "$here/counter-main.c" "$work/c4.o" -o "$work/c4-test" && "$work/c4-test"; check "counter unroll computes right" $?
"$cg" -t amd64_sysv --no-unroll -o "$work/c0.s" "$here/counter.ssa"; check "counter --no-unroll compiles" $?
[ "$(grep -c 'imulq' "$work/c0.s")" = 1 ]; check "counter --no-unroll is not unrolled" $?
# A counter with a non-power-of-two step (3) unrolls too: the guard divides by U*sc instead of masking.
"$cg" -t amd64_sysv -o "$work/s4.s" "$here/stride.ssa"; check "stride-3 loop compiles" $?
[ "$(grep -c 'imulq' "$work/s4.s")" = 5 ]; check "stride-3 loop is 4x unrolled plus remainder" $?
cc -c "$work/s4.s" -o "$work/s4.o" && cc "$here/stride-main.c" "$work/s4.o" -o "$work/s4-test" && "$work/s4-test"; check "stride-3 unroll computes right" $?
# An unsigned counter (cultw) unrolls too: the UB bottom test extends the counter with the
# header test's signedness, else a bound >= 2^31 never matches the zero-extended uend.
"$cg" -t amd64_sysv -o "$work/w4.s" "$here/wrapu.ssa"; check "unsigned counter compiles" $?
[ "$(grep -c 'movl.*%esi' "$work/w4.s")" -ge 1 ]; check "unsigned counter bottom test extends" $?
cc -c "$work/w4.s" -o "$work/w4.o" && cc "$here/wrapu-main.c" "$work/w4.o" -o "$work/w4-test" && "$work/w4-test"; check "unsigned counter unroll computes right" $?
# Downward counters (i > end, by sub or add -k, signed or unsigned, on either edge of the
# test) unroll too: the guard measures end - init in 64 bits instead of init - end.
"$cg" -t amd64_sysv -o "$work/d4.s" "$here/down.ssa"; check "downward counters compile" $?
[ "$(grep -c 'idivq' "$work/d4.s")" -ge 3 ]; check "downward counters unroll" $?
cc -c "$work/d4.s" -o "$work/d4.o" && cc "$here/down-main.c" "$work/d4.o" -o "$work/d4-test" && "$work/d4-test"; check "downward unroll computes right" $?
# Header pass-throughs: the test on extsw of a w counter against an l bound (and a bound
# reached through a Copy) unrolls too; the pass-throughs are re-emitted per unrolled copy.
"$cg" -t amd64_sysv -o "$work/m4.s" "$here/mixcls.ssa"; check "mixed-class counter compiles" $?
[ "$(grep -c 'imulq' "$work/m4.s")" = 5 ]; check "mixed-class counter is 4x unrolled plus remainder" $?
cc -c "$work/m4.s" -o "$work/m4.o" && cc "$here/mixcls-main.c" "$work/m4.o" -o "$work/m4-test" && "$work/m4-test"; check "mixed-class unroll computes right" $?
"$cg" -t amd64_sysv -o "$work/x4.s" "$here/mix2.ssa"; check "pass-through bound compiles" $?
[ "$(grep -c 'imulq' "$work/x4.s")" = 10 ]; check "pass-through and constant bounds unroll" $?
cc -c "$work/x4.s" -o "$work/x4.o" && cc "$here/mix2-main.c" "$work/x4.o" -o "$work/x4-test" && "$work/x4-test"; check "pass-through unroll computes right" $?
# pathb-cc: -funroll=3 refused, -funroll=8 accepted (it needs a front end to compile, so check the refusal only)
ruby "$repo/scripts/pathb-cc.rb" -funroll=3 -c x.cc -o "$work/x.o" 2>"$work/err"; [ $? = 2 ] && grep -q 'power of two' "$work/err"
check "pathb-cc -funroll=3 refused" $?

echo "pathb-unroll: $pass passed, $fail failed"
[ "$fail" = 0 ]
