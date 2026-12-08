# Hexagon HVX MSDA & MCC Attention Helpers (`scripts/uopgen/targets/hexagon_attention.rb`)

`UopGen::HexagonAttention` ports Multi-Scale Deformable Attention (MSDA) shape
packing/validation and MCC V69 qf16/qf32 HVX primitives from `onnxsim/tinygrad`
(`test/external/dsp/hand/{msda,mcc}/`):

- `msda_check`, `msda_shape_pack`, `msda_shape_unpack`, `msda_buffer_counts`,
  and `emit_msda_shape_h` (`msda_shape.h` / `msda_kernel.h`).
- `emit_mb_hvx_primitives_h`: V69 HVX `mbv_widen`, `mbv_narrow`, `mbv_lanesum`,
  `mbv_rowmax`, and `mbv_srecip` (`mcc/mb_hvx.h`).

Test: `tests/uop/hexagon_attention/run.sh`.
