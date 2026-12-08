# Hexagon HVX RPN & u8 RoiAlign Primitives (`scripts/uopgen/targets/hexagon_rpn.rb`)

`UopGen::HexagonRPN` ports freestanding Hexagon DSP primitives from
`onnxsim/tinygrad` (`test/external/dsp/hand/{rpn,roialign}/`):

- TopK (`topk_kernel.h`): monotone fp32→uint32 key (`tk_key`), stable descending
  LSD radix sort (`tk_radix_desc`), and ORT-exact `topk_ref`.
- Proposal Decode (`pd_kernel.h`): no-libm `pd_rint`, `pd_qdq` / `pd_qdq_fast`,
  Cephes-style `pd_expf`, and 256-entry double-QDQ delta LUT (`pd_build_lut`).
- u8 RoiAlign (`roialign_u8_kernel.h`): Q14 fixed-point `ru8_requant_params`,
  separable `ru8_axis`, and `ru8_weights`.

Test: `tests/uop/hexagon_rpn/run.sh`.
