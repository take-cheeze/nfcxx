#!/usr/bin/env bash
# CUDA's integer intrinsics that llama.cpp's ggml-cuda uses, through the nfcxx driver (device prelude in
# tools/cuda-rewrite, BUILTIN_DEFS; the emitter's SCALAR_U32 and WARP_SHUFFLES).
#   pass:    int.cu builds, links, runs on the GPU and checks every intrinsic against the CUDA definitions (0 mismatches).
#   pass:    half.cu and half_arith.cu: the 16-bit half type (conversions, __hadd, __hmul, __hfma) against CUDA host results.
#   pass:    half_native.cu (f16 compares, + - *, min, max and half2 lanes over all 65536 halves against the float operation), also
#            with NFCXX_CUDA_FMAD=0; its kernel blend uses f16 instructions only (PTX).
#   pass:    half2.cu (the packed __half2 and its pair functions) and int8.cu (8-bit integers), against host results.
#   pass:    prelude_gaps.cu (make_half2, powf within 1e-5 relative, memcpy and memset exact), also with
#            NFCXX_CUDA_FAST_MATH=1, where powf is nvcc's __powf (lg2.approx, a multiply, ex2.approx; no branches).
#   pass:    block.cu (__syncthreads_or, __reduce_add_sync, __threadfence_system, __nanosleep, __isnanf, __shfl_up_sync),
#            hmax.cu (__hmax) and math.cu (the float math and __dp4a, __ldg, __saturatef, __fdividef, within tolerances).
#   pass:    shared_bf16.cu (a static __shared__ array named like a dynamic one in another kernel; nv_bfloat162 as two lanes).
#   pass:    asm_ptx_widths.cu (CUB's ld and st inline PTX with 16-, 32- and 64-bit operands, "h" and "l" constraints).
#   pass:    bf16_class.cu (nv_bfloat16 as a 2-byte class: its operators, bit for bit against CUDA; a class with a destructor local).
#   pass:    bf16_forms.cu (__float2bfloat16, __bfloat162float, __float22bfloat162_rn, __bfloat1622float2, __low2/high2bfloat16
#            against CUDA host results, bit for bit, NaN canonical as the host).
#   pass:    tanh_fast.cu (tanhf with NFCXX_CUDA_FAST_MATH=1: tanh.approx.f32, within 2^-10 relative of the double tanh).
#   pass:    math_fns.cu (sinf, cosf, tanhf, expm1f within 1 ulp of a double reference up to 1e6; floorf, roundf, trunc
#            exact; INFINITY and FLT_MAX).
#   pass:    math_inverse.cu (atan2f, asinf, acosf, tanf, fmodf against the host, also with fast math) and
#            macro_helpers.cu (helpers behind a qualifier macro, and the host stubs of what they call).
#   pass:    wide_bits.cu (64-bit bit scans, funnel shifts, ldexp, atomicSub, 64-bit atomicCAS, clock64, ulonglong2,
#            const tables), against host results.
#   pass:    portable_fns.cu (the functions that are C++ in the device unit: strings and memory, __brev, __mulhi, __umul64hi,
#            the conversions of doubles, atomicXor, atomicInc, atomicAdd of doubles, 64-bit atomicMin and atomicMax), with a mutant.
#   pass:    ../cpu/stdlib.cu (the standard library's names in a kernel: min, max, swap, abs, limits, pair, array, traits).
#   pass:    cub_scan_op.cu (DeviceScan::ExclusiveScan with the program's operator), pointer_tables.cu (constant tables of
#            string pointers) and pow_double.cu (double pow), each with a mutant.
#   pass:    zero_temporary.cu (`return {0, false};` after a kernel that filled the block's shared memory), with a mutant.
#   pass:    small_inline.cu (small functions inline when NFCXX_INLINE_DEPTH is cut; the calls left in the PTX).
#   pass:    choice.cu (choices between two values, shifts that combine) and fp8x2.cu (cuda_fp8.h's pair conversions).
# Needs the CUDA toolkit (CUDA_HOME, default /usr/local/cuda) and an NVIDIA GPU; skips (exit 0) when missing.
set -euo pipefail
cd "$(dirname "$0")"
root=$(cd ../../.. && pwd)
cuda=${CUDA_HOME:-/usr/local/cuda}
if [ ! -f "$cuda/include/cuda_runtime.h" ] || [ ! -e "$cuda/lib64/libcudart.so" ] || ! command -v nvidia-smi >/dev/null; then
  echo "SKIP: intrinsics: needs cuda_runtime.h, libcudart and nvidia-smi (CUDA_HOME)"; exit 0
fi
fail=0
out=$(mktemp -d)
trap 'rm -rf "$out"' EXIT
export TMPDIR=$out

pass() {  # pass FILE.cu EXPECTED-SUBSTRING
  local src=$1 want=$2 name run
  name=$(basename "$src" .cu)
  if "$root/nfcxx" -c -I"$root/lib/cuda/host" -I"$cuda/include" "$src" -o "$out/$name.o" > "$out/$name.log" 2>&1 \
     && "$root/nfcxx" "$out/$name.o" -L"$cuda/lib64" -lcudart -o "$out/$name" >> "$out/$name.log" 2>&1 \
     && run=$(LD_LIBRARY_PATH="$cuda/lib64:/usr/lib/x86_64-linux-gnu" "$out/$name") && [[ "$run" == *"$want"* ]]; then
    echo "pass $name: $run"
  else
    echo "FAIL $name"; grep -v "pragma\|NV_SILENCE\|^ *\^\|^ *$\|warning" "$out/$name.log" | head -5; fail=1
  fi
}

mutant() {  # mutant FILE.cu SUBSTRING: built with -DMUTANT, the program must report mismatches (and not "0 mismatches")
  local src=$1 want=$2 name run
  name=$(basename "$src" .cu)_mutant
  if "$root/nfcxx" -c -DMUTANT -I"$root/lib/cuda/host" -I"$cuda/include" "$src" -o "$out/$name.o" > "$out/$name.log" 2>&1 \
     && "$root/nfcxx" "$out/$name.o" -L"$cuda/lib64" -lcudart -o "$out/$name" >> "$out/$name.log" 2>&1 \
     && run=$(LD_LIBRARY_PATH="$cuda/lib64:/usr/lib/x86_64-linux-gnu" "$out/$name" || true) \
     && [[ "$run" == *"no error"*"$want"* && "$run" != *" 0 mismatches"* ]]; then
    echo "mutant $name: caught: $(tail -1 <<< "$run")"
  else
    echo "FAIL $name: the mutant was not caught"; fail=1
  fi
}

refuse() {  # refuse FILE.cu MESSAGE-SUBSTRING
  local src=$1 want=$2 name rc=0
  name=$(basename "$src" .cu)
  "$root/nfcxx" -c -I"$root/lib/cuda/host" -I"$cuda/include" "$src" -o "$out/$name.o" > "$out/$name.log" 2>&1 || rc=$?
  if [ "$rc" = 3 ] && grep -q "$want" "$out/$name.log"; then
    echo "refused $name: $(grep -m1 "$want" "$out/$name.log" | cut -c1-160)"
  else
    echo "FAIL refused $name (exit $rc, expected 3 with: $want)"; fail=1
  fi
}

pass int.cu "intrinsics: no error, 0 mismatches"
pass wide_bits.cu "wide bits: no error, 0 mismatches"
pass portable_fns.cu "portable functions: no error, 0 mismatches"
mutant portable_fns.cu "mismatches"
pass ../cpu/stdlib.cu "stdlib: 0 wrong"
pass half.cu "half: no error, 0 mismatches"
pass half_arith.cu "half arith: no error, 0 mismatches"
pass half_native.cu "half native: no error, 0 mismatches"
NFCXX_CUDA_FMAD=0 pass half_native.cu "half native: no error, 0 mismatches"
pass half2.cu "half2: no error, 0 mismatches"
pass int8.cu "int8: no error, 0 mismatches"
pass half2_forms.cu "half2 forms: no error, 0 mismatches"
pass block.cu "block: no error, 0 mismatches"
pass hmax.cu "hmax: no error, 0 mismatches"
pass math.cu "math: no error, 57344 checks, 0 mismatches"
pass votes_trap.cu "votes: no error, 0 mismatches"
pass minmax.cu "minmax: no error, 0 mismatches"
pass half2_ops.cu "half2 ops: no error, 0 mismatches"
pass byvalue.cu "byvalue: no error, 0 mismatches"
pass half2_member.cu "half2 member: no error, 0 mismatches"
pass scalars.cu "scalars: no error, 0 mismatches"
pass shared_bf16.cu "shared bf16: no error, 0 mismatches"
pass prelude_gaps.cu "prelude gaps: no error, 0 mismatches"
NFCXX_CUDA_FAST_MATH=1 pass prelude_gaps.cu "prelude gaps: no error, 0 mismatches"
pass fma_round.cu "half fma: no error, 0 mismatches"
pass float2int_round.cu "float2int_rn: no error, 0 mismatches"
pass bf16_forms.cu "bf16 forms: no error, 0 mismatches"
pass bf16_class.cu "bf16 class: no error, 0 mismatches"
pass asm_ptx_widths.cu "ptx widths: no error, 0 mismatches"
pass math_fns.cu "math_fns: no error, 9175155 checks, 0 mismatches"
NFCXX_CUDA_FAST_MATH=1 pass tanh_fast.cu "tanh fast: no error, 0 mismatches"
pass math2.cu "math2: no error, 0 mismatches"
pass math_inverse.cu "math_inverse: no error, 0 mismatches"
NFCXX_CUDA_FAST_MATH=1 pass math_inverse.cu "math_inverse: no error, 0 mismatches"
pass macro_helpers.cu "macro helpers: no error, 0 mismatches"
pass min_mixed_enum_class.cu "min mixed: no error, 0 mismatches"
pass atomics.cu "atomics: no error, 0 mismatches"
pass cf2i_small.cu "cf2i small: no error, 0 mismatches"
pass cf2i_convert.cu "cf2i convert: no error, 0 mismatches"
pass ldmatrix.cu "ldmatrix: no error, 0 mismatches"
pass table_align.cu "table_align: no error, 0 mismatches"
pass int_gpu.cu "int_gpu: no error, 0 mismatches"
pass inline_device.cu "inline_device: no error, 0 mismatches"
pass unroll.cu "unroll: no error, 0 mismatches"
pass struct_slots.cu "struct_slots: no error, 0 mismatches"
pass array_slots.cu "array_slots: no error, 0 mismatches"
pass copy_words.cu "copy_words: no error, 0 mismatches"
pass vec_copy.cu "vec_copy: no error, 0 mismatches"
pass log1pf.cu "log1pf: no error, max 0 ulps over 1048576 points, 0 over the bound, 0 edge mismatches"
pass static_constexpr.cu "static constexpr: no error, 0 mismatches"
pass min_mixed_enum_class.cu "min mixed: no error, 0 mismatches"
pass define_header_skip.cu "define header skip: no error, 0 mismatches"
pass host_member_drop.cu "host member drop: no error, 0 mismatches"
pass const_tables.cu "const tables: no error, 0 mismatches"
pass global_init_bytes.cu "global init bytes: no error, 0 mismatches"
# Mutant: one device table entry changed (2 for 1): the host reference is literal, so the run must report mismatches.
if "$root/nfcxx" -c -I"$cuda/include" global_init_bytes_mutant.cu -o "$out/gim.o" > "$out/gim.log" 2>&1 \
   && "$root/nfcxx" "$out/gim.o" -L"$cuda/lib64" -lcudart -o "$out/gim" >> "$out/gim.log" 2>&1 \
   && run=$(LD_LIBRARY_PATH="$cuda/lib64:/usr/lib/x86_64-linux-gnu" "$out/gim" || true) \
   && [[ "$run" == *"mismatches"* && "$run" != *" 0 mismatches"* ]]; then
  echo "mutant global_init_bytes_mutant: caught: $run"
else
  echo "FAIL global_init_bytes_mutant: the mutant was not caught"; fail=1
fi
pass isinf_assume.cu "isinf: no error, 0 mismatches"
# Mutant: the expected value of isinf for NaN is set to 1 (the device says 0): the run must report mismatches.
if "$root/nfcxx" -c -I"$cuda/include" isinf_assume_mutant.cu -o "$out/ia.o" > "$out/ia.log" 2>&1 \
   && "$root/nfcxx" "$out/ia.o" -L"$cuda/lib64" -lcudart -o "$out/ia" >> "$out/ia.log" 2>&1 \
   && run=$(LD_LIBRARY_PATH="$cuda/lib64:/usr/lib/x86_64-linux-gnu" "$out/ia" || true) \
   && [[ "$run" == *"mismatches"* && "$run" != *" 0 mismatches"* ]]; then
  echo "mutant isinf_assume_mutant: caught: $run"
else
  echo "FAIL isinf_assume_mutant: the mutant was not caught"; fail=1
fi
pass choice.cu "choice: no error, 0 mismatches"
# choice.cu's choices between the compared values are min and max, its bytes of a word bfe, its shifted sums mad (PTX)
NFCXX_CU_CACHE=$out/ch NFCXX_KEEP_DEVICE_IR=$out/choice "$root/nfcxx" -c -I"$root/lib/cuda/host" -I"$cuda/include" choice.cu -o "$out/ch.o" > "$out/ch.log" 2>&1 || true
"$root/build/pathb-ptx-emit" --emit --sm=75 --f2i=convert --int=gpu "$out/choice.post" > "$out/choice.ptx" 2>> "$out/ch.log" || true
shape=$(for i in min.s32 max.s32 min.u32 max.u32 min.s64 max.s64 bfe.s32 mad.lo.s32; do grep -c "^  $i " "$out/choice.ptx" || true; done | xargs)
if [ "$shape" = "3 5 1 1 1 1 5 5" ]; then echo "choice: one instruction each: ok"
else echo "FAIL choice: min, max, bfe, mad: $shape (want 3 5 1 1 1 1 5 5)"; fail=1; fi
# the 8-bit float pairs: the hardware's conversions from sm_89 on, integer code below (sm_75's PTX, which the driver compiles for this GPU)
pass fp8x2.cu "fp8x2: no error, 0 pairs unpacked and 0 packed wrong"
NFCXX_SM=75 NFCXX_CUDA_JIT=1 pass fp8x2.cu "fp8x2: no error, 0 pairs unpacked and 0 packed wrong"
pass cg_tile.cu "cg tile: no error, 0 mismatches"
pass cub_block.cu "cub block: no error, 0 mismatches"
pass shared_align.cu "shared align: no error, 0 mismatches"
pass nsdmi_leaf.cu "nsdmi leaf: no error, 0 mismatches"
pass launch_arrow_args.cu "launch arrow args: no error, 0 mismatches"
pass device_const_scalar.cu "device const scalar: no error, 0 mismatches"
pass half2_cmp.cu "half2 cmp: no error, 0 mismatches"
# the emitter's last passes (mem_opt.cpp): constant bank loads, reductions, 32-bit arithmetic, vector accesses, bytes to float
pass mem_opt.cu "mem opt: no error, 0 wrong"
NFCXX_SM=75 NFCXX_CUDA_JIT=1 pass mem_opt.cu "mem opt: no error, 0 wrong"
NFCXX_IR_OPT=off pass mem_opt.cu "mem opt: no error, 0 wrong"
pass memcpy_unaligned.cu "memcpy unaligned: no error, 0 wrong"
pass shift_offsets.cu "shift offsets: no error, 0 wrong"
NFCXX_IR_OPT=off pass shift_offsets.cu "shift offsets: no error, 0 wrong"
# a check that one thread fails alone, in kernels with warp-wide operations: a fault and an exit, no trap, and the grid ends with an error
pass check_stop.cu "check stop: 0 wrong"
for m in bounds null; do
  if run=$(LD_LIBRARY_PATH="$cuda/lib64:/usr/lib/x86_64-linux-gnu" "$out/check_stop" $m 2>&1) && [ "$run" = "check stop $m: stopped" ]; then echo "check stop $m: ok"; else echo "FAIL check stop $m: $run"; fail=1; fi
done
pass device_forms.cu "device forms: no error, 0 mismatches"
pass member_ref.cu "member ref: no error, 0 mismatches"
pass cub_device_int.cu "cub device int: no error, 0 mismatches"
# DeviceScan::ExclusiveScan with the program's operator (one that does not commute); the mutant's operator composes the
# other way round, so the sizes above two must differ
pass cub_scan_op.cu "cub scan op: no error, 0 of 9 sizes mismatch"
mutant cub_scan_op.cu "7 of 9 sizes mismatch"
# tables with addresses in them (string pointers), and double pow
pass pointer_tables.cu "pointer tables: no error, 0 mismatches"
mutant pointer_tables.cu "mismatches"
pass pow_double.cu "pow double: no error, 0 mismatches"
mutant pow_double.cu "mismatches"
# a returned aggregate of zeros is a constant, not block-shared memory (which the kernel before it left full of ones)
pass zero_temporary.cu "zero temporary: no error, 0 mismatches"
mutant zero_temporary.cu "mismatches"
# With the inlining depth cut and no inlining in the IR passes (--ir-opt=sroa), small functions still inline
# (pathb-ptx-emit --inline-small): the kernel calls mix only,
# and with NFCXX_INLINE_SMALL=0 it calls the helpers too. The values are the same either way.
for small in "" 0; do
  if NFCXX_CU_CACHE=$out/sic$small NFCXX_INLINE_DEPTH=0 NFCXX_INLINE_SMALL=$small "$root/nfcxx" -c --ir-opt=sroa -I"$root/lib/cuda/host" -I"$cuda/include" small_inline.cu -o "$out/si$small.o" > "$out/si$small.log" 2>&1 \
     && "$root/nfcxx" "$out/si$small.o" -L"$cuda/lib64" -lcudart -o "$out/si$small" >> "$out/si$small.log" 2>&1 \
     && run=$(LD_LIBRARY_PATH="$cuda/lib64:/usr/lib/x86_64-linux-gnu" "$out/si$small") && [[ "$run" == *"no error, 0 mismatches"* ]]; then
    calls=$(cat "$out"/sic$small/cu/*/small_inline.groups/*.ptx | awk '/^\.visible \.entry/ { on = 1 } on && / call / { n++ } on && /^}/ { on = 0 } END { print n + 0 }')
    if { [ -z "$small" ] && [ "$calls" = 1 ]; } || { [ "$small" = 0 ] && [ "$calls" -gt 1 ]; }; then
      echo "pass small_inline (NFCXX_INLINE_DEPTH=0${small:+ NFCXX_INLINE_SMALL=0}): $calls call(s) in the kernel"
    else
      echo "FAIL small_inline (NFCXX_INLINE_SMALL='$small'): $calls calls in the kernel"; fail=1
    fi
  else
    echo "FAIL small_inline (NFCXX_INLINE_SMALL='$small')"; grep -m3 -E 'error|refused' "$out/si$small.log"; fail=1
  fi
done
mutant small_inline.cu "mismatches"
# A shared library with device-wide CUB (a Python extension, say): the archive has to be position-independent.
for b in pathb gcc; do
  if NFCXX_BACKEND=$b "$root/nfcxx" -fPIC -shared -I"$root/lib/cuda/host" -I"$cuda/include" cub_device_int.cu -L"$cuda/lib64" -lcudart -o "$out/cub_$b.so" > "$out/cub_so.log" 2>&1; then
    echo "pass cub_device_int as a shared library ($b)"
  else
    echo "FAIL cub_device_int as a shared library ($b)"; grep -E 'error|relocation' "$out/cub_so.log" | head -3; fail=1
  fi
done
refuse refuse_cub.cu "cub::DeviceScan at line"
refuse refuse_host_static.cu "host variable table read in device code"
pass static_const_scalar.cu "static const scalar: no error, 0 mismatches"
# half_native.cu's kernel blend keeps its halves in f16 instructions: no conversion of a half to float, and a half2 is
# split and packed by moves of 16-bit registers, not by shifts and masks.
NFCXX_CU_CACHE=$out/hn "$root/nfcxx" -c -I"$root/lib/cuda/host" -I"$cuda/include" half_native.cu -o "$out/hn.o" > "$out/hn.log" 2>&1 || true
shape=$(cat "$out"/hn/cu/*/*.groups/*.ptx 2>/dev/null | awk '/\.entry/ { on = /blend/; if (on) n++ }
  on && (/cvt\.f32\.f16/ || /(shl\.b32|shr\.u32) .*, 16;/ || /and\.b32 .*, 65535;/) { bad++ } on && /mul\.(rn\.)?f16 / { mul++ }
  END { print n + 0, bad + 0, (mul > 0) + 0 }')
if [ "$shape" = "1 0 1" ]; then echo "half_native blend: f16 instructions only: ok"
else echo "FAIL half_native blend: kernels, integer or float detours, has mul.f16: $shape (want 1 0 1)"; fail=1; fi
# Mutant: the device sees K = 4 while the host expects 3, so the check must see mismatches.
if "$root/nfcxx" -c -I"$root/lib/cuda/host" -I"$cuda/include" static_const_scalar_mutant.cu -o "$out/scm.o" > "$out/scm.log" 2>&1 \
   && "$root/nfcxx" "$out/scm.o" -L"$cuda/lib64" -lcudart -o "$out/scm" >> "$out/scm.log" 2>&1 \
   && run=$(LD_LIBRARY_PATH="$cuda/lib64:/usr/lib/x86_64-linux-gnu" "$out/scm" || true) \
   && [[ "$run" == *"mismatches"* && "$run" != *" 0 mismatches"* ]]; then
  echo "mutant static_const_scalar: caught: $run"
else
  echo "FAIL static_const_scalar: the mutant was not caught"; fail=1
fi
exit $fail
