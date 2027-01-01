#!/bin/bash
# FMA contraction of tools/pathb-cg (opt.cpp's contract_fma, x64-isel/x64-emit): a * b + c into one
# vfmadd213 instruction, rounded once. Only with --fma (the driver: -mfma / -march= with FMA, and
# -ffp-contract=fast): a separate mul and add round twice, and contraction changes the result.
#
#   bash tests/pathb-fma/run.sh
set -u
here=$(cd "$(dirname "$0")" && pwd -P)
repo=$(cd "$here/../.." && pwd -P)
pass=0; fail=0
check() { if [ "$2" = 0 ]; then pass=$((pass + 1)); else fail=$((fail + 1)); echo "FAIL $1"; fi; }
cg=$repo/build/pathb-cg/pathb-cg
[ -x "$cg" ] || ruby "$repo/scripts/pathb-cg.rb" --quiet || { echo "SKIP: cannot build pathb-cg"; exit 0; }
work=$(mktemp -d); trap 'rm -rf "$work"' EXIT
"$cg" -t amd64_sysv --fma -o "$work/fma.s" "$here/fma.ssa"; check "--fma compiles" $?
grep -q 'vfmadd213sd' "$work/fma.s" && grep -q 'vfmadd213ss' "$work/fma.s"; check "--fma contracts d and s" $?
[ "$(grep -c 'vfmadd213sd' "$work/fma.s")" = 3 ]; check "the loop contracts both adds" $?
"$cg" -t amd64_sysv -o "$work/plain.s" "$here/fma.ssa"; check "plain compiles" $?
! grep -q 'vfmadd213' "$work/plain.s"; check "without --fma nothing contracts" $?
grep -q 'mulsd' "$work/plain.s" && grep -q 'addsd' "$work/plain.s"; check "plain keeps mul and add" $?
# The contracted code computes the same values (within the single rounding FMA does)
cc -c "$work/fma.s" -o "$work/fma.o" && cc -lm "$here/main.c" "$work/fma.o" -o "$work/fma-test" && "$work/fma-test"; check "contracted code computes fma values" $?
# The driver's -m options: -mfma (and -march= with FMA) yield --fma; -mno-fma and a plain -mavx2 do not
ruby -I"$repo/scripts" -e '
require "pathb-options"
raise "-mfma" unless PathbOptions.machine_flags(%w[-mfma]) == ["--fma"]
raise "-march=haswell" unless PathbOptions.machine_flags(%w[-march=haswell]).include?("--fma")
raise "-mno-fma" if PathbOptions.machine_flags(%w[-mfma -mno-fma]).include?("--fma")
raise "-mavx2" if PathbOptions.machine_flags(%w[-mavx2]).include?("--fma")
' 2>"$work/err"; check "machine_flags gates --fma on FMA" $?
echo "pathb-fma: $pass passed, $fail failed"
[ "$fail" = 0 ]
