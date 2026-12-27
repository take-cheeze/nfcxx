#!/usr/bin/env bash
# CPU-only GPU check: tools/pathb-ptx-emit lowers tests/gpu/mul2.ir to PTX, and the ptx-interp
# interpreter runs it with the launch tests/gpu/launch.c uses (8 blocks of 128 threads, N=1000,
# 64 guard ints past b, a[i] = i - 299). No GPU and no CUDA are needed.
# The mutants must be caught, which shows the check notices a wrong multiplier and a missing bounds check.
set -euo pipefail
cd "$(dirname "$0")"
root=$(cd ../.. && pwd)
[ -x "$root/build/pathb-ptx-emit" ] || ninja -C "$root/tools/pathb-ptx-emit" >/dev/null || exit 1
# The PTX emitter: the C++ tool (tools/pathb-ptx-emit).
emit_ptx() {
  [ -x "$root/build/pathb-ptx-emit" ] || ninja -C "$root/tools/pathb-ptx-emit" >/dev/null || return 1
  "$root/build/pathb-ptx-emit" --emit "$@"
}
out=$(mktemp -d)
trap 'rm -rf "$out"' EXIT

gcc -std=c11 -O2 -Wall -Wextra -Werror -pedantic -o "$out/ptxi" ptx-interp/ptxi.c
emit_ptx mul2.ir > "$out/mul2.ptx"

launch=(mul2 --grid 8 --block 128 ptr:1064:iota=-299 ptr:1064 s32:1000 --dump 1)

# check FILE: one value per line (buffer b). b[i] == 2*a[i] for i < 1000; the guard ints are zero.
check() {
  awk 'BEGIN { bad = 0; guard = 0 }
       { i = NR - 1
         if (i < 1000) { if ($1 + 0 != 2 * (i - 299)) bad++ }
         else if ($1 + 0 != 0) guard++ }
       END { if (NR != 1064) { printf "  wrong line count %d\n", NR; exit 1 }
             printf "  %d elements, %d mismatches, %d guard writes\n", 1000, bad, guard
             exit (bad != 0 || guard != 0) }' "$1"
}

"$out/ptxi" "$out/mul2.ptx" "${launch[@]}" > "$out/out.txt"
check "$out/out.txt"
echo "mul2 on the PTX interpreter: ok"

# Mutant 1: a wrong multiplier. Mutant 2: the bounds check against 2000, so threads 1000..1023 write
# into the guard ints. Each must fail the interpreter or the check.
sed 's/mul.lo.s32 \(%r[0-9]*\), \(%r[0-9]*\), 2;/mul.lo.s32 \1, \2, 3;/' "$out/mul2.ptx" > "$out/mul3.ptx"
# (the registers are whatever the emitter numbered them: promotion changes the numbers, so match any pair)
sed 's/setp.lt.s32 %p0, \(%r[0-9]*\), \(%r[0-9]*\);/setp.lt.s32 %p0, \1, 2000;/' "$out/mul2.ptx" > "$out/nobounds.ptx"
for m in mul3 nobounds; do
  status=0
  "$out/ptxi" "$out/$m.ptx" "${launch[@]}" > "$out/$m.out" || status=$?
  if [ "$status" -eq 0 ] && check "$out/$m.out"; then
    echo "mutant $m was not caught" >&2
    exit 1
  fi
  echo "mutant $m caught (interpreter exit $status)"
done

# An instruction the interpreter does not model is refused before it runs (exit 3). A fence is not modelled (bar.sync and
# atom are, see run_sched.sh). (the first load of the kernel, whatever its registers are: promotion changes the numbers)
sed '0,/ld\(.global\)\?.s32 %r[0-9]*, \[%rd[0-9]*\];/s//&\n  fence.sc.gpu;/' "$out/mul2.ptx" > "$out/fence.ptx"
status=0
"$out/ptxi" "$out/fence.ptx" "${launch[@]}" > /dev/null 2>&1 || status=$?
[ "$status" -eq 3 ] || { echo "fence: expected exit 3, got $status" >&2; exit 1; }
echo "unsupported instruction refused (exit 3)"

# A launch that runs past b (2000 elements against a 1064-element buffer) must fault (exit 4).
status=0
"$out/ptxi" "$out/mul2.ptx" mul2 --grid 9 --block 128 ptr:1064:iota=-299 ptr:1064 s32:2000 > /dev/null 2>&1 || status=$?
[ "$status" -eq 4 ] || { echo "out-of-bounds launch: expected exit 4, got $status" >&2; exit 1; }
echo "out-of-bounds access faults (exit 4)"

# Device helpers (tests/gpu/device/helper.ir): helper_kernel calls square_plus_one, which calls square, so the PTX has
# .func bodies and call instructions. The same launch as tests/gpu/device/launch_helper.c: out[i] = in[i]^2 + 1 for
# i < 1000 (in[i] = i - 300), and the guard ints stay zero. A mutant (+1 becomes +2) must be caught.
emit_ptx --inline=off "$root/tests/gpu/device/helper.ir" > "$out/helper.ptx"
hlaunch=(helper_kernel --grid 8 --block 128 ptr:1064:iota=-300 ptr:1064 s32:1000 --dump 1)
check_helper() {
  awk 'BEGIN { bad = 0; guard = 0 }
       { i = NR - 1
         if (i < 1000) { if ($1 + 0 != (i - 300) * (i - 300) + 1) bad++ }
         else if ($1 + 0 != 0) guard++ }
       END { if (NR != 1064) { printf "  wrong line count %d\n", NR; exit 1 }
             printf "  %d elements, %d mismatches, %d guard writes\n", 1000, bad, guard
             exit (bad != 0 || guard != 0) }' "$1"
}
"$out/ptxi" "$out/helper.ptx" "${hlaunch[@]}" > "$out/helper.out"
check_helper "$out/helper.out"
echo "helper_kernel (calls .func square_plus_one, which calls square) on the PTX interpreter: ok"

sed '/^\.func .*square_plus_one(/,/^}/ s/add\.s32 \(%r[0-9]*\), \(%r[0-9]*\), 1;/add.s32 \1, \2, 2;/' "$out/helper.ptx" > "$out/helper_mut.ptx"
status=0
"$out/ptxi" "$out/helper_mut.ptx" "${hlaunch[@]}" > "$out/helper_mut.out" || status=$?
if [ "$status" -eq 0 ] && check_helper "$out/helper_mut.out"; then
  echo "helper mutant was not caught" >&2
  exit 1
fi
echo "helper mutant caught (interpreter exit $status)"

# A call of a function the module does not define is refused (exit 3).
sed 's/call (\(%r[0-9]*\)), square_plus_one, /call (\1), no_such_function, /' "$out/helper.ptx" > "$out/helper_nocallee.ptx"
status=0
"$out/ptxi" "$out/helper_nocallee.ptx" "${hlaunch[@]}" > /dev/null 2>&1 || status=$?
[ "$status" -eq 3 ] || { echo "undefined callee: expected exit 3, got $status" >&2; exit 1; }
echo "call of an undefined function refused (exit 3)"

# Structs and unions by value (device/struct_int.ir, integer members only): a struct parameter is a byte array of the
# caller's copy, a struct result is the func_retval0 array, a struct argument is copied into the callee's array, and
# a union is passed like a struct, as nvcc passes them. The host's bytes are the arguments p = {3, 5}, u = 7 and
# m = {10, -2, 3, 4}; out[i] = (3 + i + 5) + 7 + (bump(m with a += i)'s sum) = 35 + 2i, guards zero. A mutant (the
# struct result read at the wrong offset) must be caught.
emit_ptx --inline=off "$root/tests/gpu/device/struct_int.ir" > "$out/struct_int.ptx"
slaunch=(struct_kernel --grid 8 --block 128 ptr:1064 s32:1000 bytes:0300000005000000 bytes:07000000
         bytes:0a000000feff030004000000 --dump 0)
check_struct() {
  awk 'BEGIN { bad = 0; guard = 0 }
       { i = NR - 1
         if (i < 1000) { if ($1 + 0 != 35 + 2 * i) bad++ }
         else if ($1 + 0 != 0) guard++ }
       END { if (NR != 1064) { printf "  wrong line count %d\n", NR; exit 1 }
             printf "  %d elements, %d mismatches, %d guard writes\n", 1000, bad, guard
             exit (bad != 0 || guard != 0) }' "$1"
}
"$out/ptxi" "$out/struct_int.ptx" "${slaunch[@]}" > "$out/struct_int.out"
check_struct "$out/struct_int.out"
echo "struct parameters on the PTX interpreter: ok"
sed '/^\.func (\.param \.align 4 \.b8 func_retval0\[8\]) mk_p8/,/^}/ s/func_retval0+4\]/func_retval0+0]/' \
  "$out/struct_int.ptx" > "$out/struct_int_mut.ptx"
status=0
"$out/ptxi" "$out/struct_int_mut.ptx" "${slaunch[@]}" > "$out/struct_int_mut.out" || status=$?
if [ "$status" -eq 0 ] && check_struct "$out/struct_int_mut.out"; then
  echo "struct mutant was not caught" >&2
  exit 1
fi
echo "struct mutant caught (interpreter exit $status)"

# Inlined helpers (--inline=device): a static helper every call of which is inlined is not emitted; a helper of external
# linkage is (the module's interface, as nvcc keeps it); a static helper of more than 32768 IR forms that the kernel calls
# twice stays one .func with two calls (flash attention's tile kernel for a head size of 256 had two 658K-line copies
# of flash_attn_tile_iter beside its unused .func).
{
  echo '(ir-module "inline_dead.cpp" (layout (short 2) (int 4) (long 8) (long_long 8) (pointer 8) (float 4) (double 8) (long_double 16)))'
  echo '(function "small_static" (ret int) (params (param %0 "x" int)) (static) (let %1 int (wadd int %0 (const int 1))) (return %1))'
  echo '(function "small_extern" (ret int) (params (param %0 "x" int)) (let %1 int (wadd int %0 (const int 2))) (return %1))'
  awk 'BEGIN { printf "(function \"big_static\" (ret int) (params (param %%0 \"x\" int)) (static)"
               for (i = 1; i < 12000; i++) printf " (let %%%d int (wadd int %%%d (const int %d)))", i, i - 1, i % 7
               print " (return %11999))" }'
  echo '(function "k" (ret void) (params (param %0 "out" (ptr int)) (param %1 "v" int)) (let %2 int (call int &"small_static" %1)) (let %3 int (call int &"small_extern" %2)) (let %4 int (call int &"big_static" %3)) (let %5 int (call int &"big_static" %4)) (store int %0 %5) (return))'
} > "$out/inline_dead.ir"
emit_ptx --kernel=k "$out/inline_dead.ir" > "$out/inline_dead.ptx"
if ! grep -q 'small_static' "$out/inline_dead.ptx" && grep -q '^\.func (\.reg \.b32 %rv) small_extern(' "$out/inline_dead.ptx" \
   && [ "$(grep -c '^\.func (\.reg \.b32 %rv) big_static(' "$out/inline_dead.ptx")" = 1 ] \
   && [ "$(grep -c 'call (%r[0-9]*), big_static' "$out/inline_dead.ptx")" = 2 ]; then
  echo "inlined helpers: dead static helper dropped, big helper called: ok"
else
  echo "inlined helpers: FAIL" >&2
  exit 1
fi


# An int index that is a value plus a constant (--index-fold, on by default): the element address is the value's, moved by
# the constant times the element size, so the load can take it as an offset; through a promoted slot too. The sums are
# nadd, signed arithmetic the IR marks as not overflowing (pathb-dump --nsw); the same sums as wrapping wadd (the IR of
# NFCXX_CUDA_NSW=0) are not folded: their int index is its 32-bit value. The kernel reads in[i + 1] + in[i + 2] (i = 3,
# in[k] = 10 + k): 29 with the fold and without it.
emit_ptx --kernel=k index_fold.ir > "$out/index_fold.ptx"
emit_ptx --index-fold=off --kernel=k index_fold.ir > "$out/index_fold_off.ptx"
sed 's/(nadd int /(wadd int /' index_fold.ir > "$out/index_fold_wrap.ir"
emit_ptx --kernel=k "$out/index_fold_wrap.ir" > "$out/index_fold_wrap.ptx"
folded=$(grep -cE 'add\.s64 %rd[0-9]+, %rd[0-9]+, (4|8);' "$out/index_fold.ptx" || true)
for v in index_fold index_fold_off index_fold_wrap; do
  r=$("$out/ptxi" "$out/$v.ptx" k --grid 1 --block 1 ptr:1 ptr:8:iota=10 s32:3 --dump 0)
  [ "$r" = 29 ] || { echo "$v on the interpreter: $r, not 29" >&2; exit 1; }
done
if [ "$folded" = 2 ] && ! grep -qE 'add\.s64 %rd[0-9]+, %rd[0-9]+, (4|8);' "$out/index_fold_off.ptx" &&
   ! grep -qE 'add\.s64 %rd[0-9]+, %rd[0-9]+, (4|8);' "$out/index_fold_wrap.ptx"; then
  echo "index plus a constant as an address offset: ok"
else
  echo "index plus a constant: FAIL ($folded offsets)" >&2
  exit 1
fi
# An element address through a field's address (offset 8 of the parameter) with an index that is a constant times a value
# plus a constant (2 * (i + 1), and that plus 1): the parameter's element of 2 * i, then 16 and 20 bytes, the constants
# last, as load offsets. The null checks of both addresses test the parameter they are computed from, and the second, a
# repeat of the first that it dominates, goes (pathb-ptx-emit's check_prove.cpp, "Repeated checks"). The kernel reads
# in[2 + 2 * (i + 1)] + in[2 + 2 * (i + 1) + 1] (i = 3, in[k] = 10 + k): 41 with the folds and without them (the
# interpreter has no trap: the run is without the checks).
emit_ptx --kernel=k addr_fold.ir > "$out/addr_fold.ptx"
for o in "" "--index-fold=off"; do
  # shellcheck disable=SC2086
  emit_ptx --checks=off $o --kernel=k addr_fold.ir > "$out/addr_fold_run.ptx"
  r=$("$out/ptxi" "$out/addr_fold_run.ptx" k --grid 1 --block 1 ptr:1 ptr:16:iota=10 s32:3 --dump 0)
  [ "$r" = 41 ] || { echo "addr_fold $o on the interpreter: $r, not 41" >&2; exit 1; }
done
inreg=$(sed -n 's/.*ld\.param\.u64 \(%rd[0-9]*\), \[k_param_1\];.*/\1/p' "$out/addr_fold.ptx")
if grep -qE 'add\.s64 %rd[0-9]+, %rd[0-9]+, 16;' "$out/addr_fold.ptx" && grep -qE 'add\.s64 %rd[0-9]+, %rd[0-9]+, 20;' "$out/addr_fold.ptx" \
   && [ "$(grep -c "setp\.eq\.u64 %p[0-9]*, $inreg, 0;" "$out/addr_fold.ptx")" = 1 ] \
   && [ "$(grep -c 'setp\.eq\.u64' "$out/addr_fold.ptx")" = 1 ]; then
  echo "field offsets and scaled indices as address offsets, null checks of the parameter: ok"
else
  echo "field offsets and scaled indices: FAIL" >&2
  exit 1
fi

# Scheduling and synchronization: every schedule of the paper's megakernel, barriers, deadlock, and the caps (ptx-interp/run_sched.sh).
ptx-interp/run_sched.sh
# The timing model: per-thread cycle estimates, barriers, --sms, --lat, and the range over schedules (ptx-interp/timing).
ptx-interp/timing/run_timing.sh

# ld.const reads a module's constant by its name, or through a register that holds its address in that space; a read past the
# object is a fault (exit 4).
cat > "$out/const.ptx" <<'X'
.version 8.0
.target sm_80
.address_size 64
.visible .const .align 4 .b8 table[8] = {1,0,0,0,40,0,0,0};
.visible .entry k(.param .u64 k_param_0)
{
  .reg .b32 %r<4>;
  .reg .b64 %rd<4>;
  ld.param.u64 %rd0, [k_param_0];
  ld.const.s32 %r0, [table+4];
  mov.u64 %rd1, table;
  cvta.const.u64 %rd2, %rd1;
  cvta.to.const.u64 %rd3, %rd2;
  ld.const.s32 %r1, [%rd3+0];
  add.s32 %r2, %r0, %r1;
  st.global.s32 [%rd0], %r2;
  ret;
}
X
got=$("$out/ptxi" "$out/const.ptx" k --grid 1 --block 1 ptr:1 --dump 0)
[ "$got" = 41 ] || { echo "ld.const: expected 41, got $got" >&2; exit 1; }
sed 's/table+4/table+8/' "$out/const.ptx" > "$out/const_past.ptx"
status=0
"$out/ptxi" "$out/const_past.ptx" k --grid 1 --block 1 ptr:1 > /dev/null 2>&1 || status=$?
[ "$status" -eq 4 ] || { echo "ld.const past the object: expected exit 4, got $status" >&2; exit 1; }
echo "ld.const: ok"
