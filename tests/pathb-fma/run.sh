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
# The acc loop unrolls 4x (counter unroll); the invariant add is contracted once, hoisted out of
# the loop by GVN, and the s-dependent add once in each of the unrolled and remainder loops.
[ "$(grep -c 'vfmadd213sd' "$work/fma.s")" = 4 ]; check "the loop contracts its adds" $?
"$cg" -t amd64_sysv --fma --no-unroll -o "$work/fma-nu.s" "$here/fma.ssa"; check "--fma --no-unroll compiles" $?
[ "$(grep -c 'vfmadd213sd' "$work/fma-nu.s")" = 3 ]; check "without unrolling the loop contracts both adds" $?
"$cg" -t amd64_sysv -o "$work/plain.s" "$here/fma.ssa"; check "plain compiles" $?
! grep -q 'vfmadd213' "$work/plain.s"; check "without --fma nothing contracts" $?
grep -q 'mulsd' "$work/plain.s" && grep -q 'addsd' "$work/plain.s"; check "plain keeps mul and add" $?
# The contracted code computes the same values (within the single rounding FMA does)
cc -c "$work/fma.s" -o "$work/fma.o" && cc -lm "$here/main.c" "$work/fma.o" -o "$work/fma-test" && "$work/fma-test"; check "contracted code computes fma values" $?
# Vector FMA: a vectorized mul + add becomes one vfmadd213pd, only with --fma -V -Y
"$cg" -V -Y --fma -o "$work/vfma.s" "$here/vfma.ssa"; check "--fma -V -Y compiles" $?
grep -q 'vfmadd213pd' "$work/vfma.s"; check "vector loop contracts to vfmadd213pd" $?
"$cg" -V -Y -o "$work/vplain.s" "$here/vfma.ssa"; check "-V -Y compiles" $?
! grep -q 'vfmadd213' "$work/vplain.s" && grep -q 'vmulpd' "$work/vplain.s"; check "without --fma the vector loop keeps vmulpd" $?
cc -c "$work/vfma.s" -o "$work/vfma.o" && cc "$here/vfma-main.c" "$work/vfma.o" -lm -o "$work/vfma-test" && "$work/vfma-test"; check "vector FMA computes fma values" $?
# 64-byte double vectors with -Yz (compile-only: this host may lack AVX-512, so no execution here)
"$cg" -V -Yz -o "$work/vz.s" "$here/vfma.ssa"; check "-V -Yz compiles" $?
grep -q '%zmm0' "$work/vz.s" && ! grep -q '%ymm' "$work/vz.s"; check "double loop vectorizes to zmm" $?
"$cg" -V -Yz --fma -o "$work/vzf.s" "$here/vfma.ssa"; check "-V -Yz --fma compiles" $?
grep -q 'vfmadd213pd %zmm' "$work/vzf.s"; check "vector FMA on zmm" $?
cc -c "$work/vzf.s" -o "$work/vzf.o"; check "zmm FMA assembles" $?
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
