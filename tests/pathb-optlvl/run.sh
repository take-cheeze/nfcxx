#!/bin/bash
# scripts/pathb-cc.rb's -O levels (docs/notes/o3-gaps.md): -O0 keeps inline only (no hoist-pure, no vectorizing:
# dropping inlining breaks thread_local in a new thread, tests/cxx-driver), -Og keeps inline only
# (tight caps), -O1/-O2/-O3/-O4 run inline,hoist-pure (the -O3/-O4 inliner caps are wider), -Os/-Oz set --optsize.
# An explicit --ir-opt= wins over the level, in either order. -Ofast and unknown -O* are refused.
# The unit is fed with --lto-ir (the IR passes run on it) and NFCXX_PATHB_IL=1 (the output is the QBE IL):
# no front end is needed. goto_inline.ir's two calls to pick are inlined when the passes run.
#
#   bash tests/pathb-optlvl/run.sh
set -u
here=$(cd "$(dirname "$0")" && pwd -P)
repo=$(cd "$here/../.." && pwd -P)
pass=0; fail=0
check() { if [ "$2" = 0 ]; then pass=$((pass + 1)); else fail=$((fail + 1)); echo "FAIL $1"; fi; }

export NFCXX_PATHB_IR_OPT_BACKEND=ruby NFCXX_PATHB_SSA_BUILD_BACKEND=ruby NFCXX_PATHB_IL=1
work=$(mktemp -d); trap 'rm -rf "$work"' EXIT
il() { # LEVEL-ARGS...: the number of calls in the IL of a -c of goto_inline.ir
  ruby "$repo/scripts/pathb-cc.rb" --lto-ir="$repo/tests/pathb-ir-opt/goto_inline.ir" "$@" -o "$work/out.il" 2>"$work/err" \
    && grep -c 'call' "$work/out.il"
}
# -O0 keeps inline (the calls are inlined) but not hoist-pure or vectorizing
[ "$(il -O0)" = 1 ]; check "-O0 keeps inline" $?
# -O2 (the default) and -O3: the calls are inlined
[ "$(il -O2)" = 1 ]; check "-O2 inlines" $?
[ "$(il -O3)" = 1 ]; check "-O3 inlines" $?
# -Og and -Os keep inline (their caps are tighter; pick is small)
[ "$(il -Og)" = 1 ]; check "-Og keeps inline only" $?
[ "$(il -Os)" = 1 ]; check "-Os inlines" $?
# an explicit --ir-opt= wins over the level, in either order
[ "$(il -O0 --ir-opt=inline)" = 1 ]; check "-O0 --ir-opt=inline inlines" $?
[ "$(il --ir-opt=inline -O0)" = 1 ]; check "--ir-opt=inline -O0 inlines" $?
[ "$(il -O3 --ir-opt=none)" = 3 ]; check "-O3 --ir-opt=none takes the passes off" $?
# -Ofast and unknown -O* are refused
ruby "$repo/scripts/pathb-cc.rb" -Ofast -c x.cc -o "$work/x.o" 2>"$work/err"; [ $? = 2 ] && grep -q 'only -O' "$work/err"
check "-Ofast refused" $?
ruby "$repo/scripts/pathb-cc.rb" -O9 -c x.cc -o "$work/x.o" 2>"$work/err"; [ $? = 2 ] && grep -q 'only -O' "$work/err"
check "-O9 refused" $?

echo "pathb-optlvl: $pass passed, $fail failed"
[ "$fail" = 0 ]
