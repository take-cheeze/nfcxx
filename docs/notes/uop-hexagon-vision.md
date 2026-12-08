# Hexagon HVX Vision & Layout Kernels (`scripts/uopgen/targets/hexagon_vision.rb`)

`UopGen::HexagonVision` ports header-only Hexagon HVX vision and layout kernels
from `onnxsim/tinygrad` (`test/external/dsp/hand/{layout,roialign,rpn}/`):

- `emit_layout_transpose_h`: `transpose_chw_hwc_scalar` and 32×32 HVX
  `Q6_W_vshuff_VVR` 5-round zip `transpose_chw_hwc_hvx`.
- `emit_roialign_h`: channels-last `roialign_hwc` (4-tap bilinear FMA across
  128-byte HVX vectors + `l2fetch`).
- `emit_nms_h`: ORT-exact `nms_suppress_exact`, stable merge-sort `nms_order`,
  `nms_scalar`, and HVX qfloat uncertainty-band constants (`NMS_K1M`, `NMS_K2`).

Test: `tests/uop/hexagon_vision/run.sh`.
