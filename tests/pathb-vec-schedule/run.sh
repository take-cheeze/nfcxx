#!/bin/bash
# Vector instruction scheduling (tools/pathb-cg/opt.cpp's schedule): pure Vec operations move
# within a run, like the scalar ones; loads, stores and gathers keep their order. mix.ssa
# vectorizes to ymm work under -V -Y; both the scheduled and --no-schedule forms compute right.
#
#   bash tests/pathb-vec-schedule/run.sh
set -u
here=$(cd "$(dirname "$0")" && pwd -P)
repo=$(cd "$here/../.." && pwd -P)
pass=0; fail=0
check() { if [ "$2" = 0 ]; then pass=$((pass + 1)); else fail=$((fail + 1)); echo "FAIL $1"; fi; }
cg=$repo/build/pathb-cg/pathb-cg
[ -x "$cg" ] || ruby "$repo/scripts/pathb-cg.rb" --quiet || { echo "SKIP: cannot build pathb-cg"; exit 0; }
work=$(mktemp -d); trap 'rm -rf "$work"' EXIT
"$cg" -t amd64_sysv -V -Y -o "$work/mix.s" "$here/mix.ssa"; check "mix vectorizes" $?
grep -q 'vdivpd' "$work/mix.s" && grep -q 'vmulpd' "$work/mix.s"
check "mix emits vector ops" $?
cc -c "$work/mix.s" -o "$work/mix.o" && cc "$here/mix-main.c" "$work/mix.o" -lm -o "$work/mix-test" && "$work/mix-test"
check "scheduled mix computes right" $?
"$cg" -t amd64_sysv -V -Y --no-schedule -o "$work/mix-ns.s" "$here/mix.ssa"; check "--no-schedule mix vectorizes" $?
cc -c "$work/mix-ns.s" -o "$work/mix-ns.o" && cc "$here/mix-main.c" "$work/mix-ns.o" -lm -o "$work/mix-ns-test" && "$work/mix-ns-test"
check "--no-schedule mix computes right" $?
echo "pathb-vec-schedule: $pass passed, $fail failed"
[ "$fail" = 0 ]
