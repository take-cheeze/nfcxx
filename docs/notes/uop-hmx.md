# Hexagon HMX & qfloat C emitters (`scripts/uopgen/targets/hmx.rb`)

`UopGen::HMX` ports the Hexagon V68+/V69+ HMX tensor-core and qfloat (qf32)
C-intrinsic helpers from `onnxsim/tinygrad` (`tinygrad/runtime/ops_dsp.py`):

- `emit_hmx_fp16_wmma_c`: 32×32 fp16 tile WMMA (`D = rne_fp16(C + A·B)`) with
  both hardware `mxmem`/`acc` inline asm and `HMX_REF` scalar bit-level fp16
  reference for QEMU testing.
- `emit_hmx_i8_wmma_c`: 64×32 int8 `:cm` tile WMMA (`D = C + A·B`) with both
  4-plane `:cm.ub` inline asm and `HMX_REF` reference.
- `emit_qfloat_mul_helpers`: V68+ `__hvx_mulsf` `+v` IEEE-sf barrier for
  computed×computed vector multiplies.
- `emit_qfloat_math_helpers`: V68+ `__TG_EXP2`, `__TG_RECIP`, `__TG_SQRT`
  vector and scalar helpers.

Test: `tests/uop/hmx/run.sh`.
