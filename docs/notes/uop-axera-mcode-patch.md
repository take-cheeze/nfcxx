# Axera AX650 byte-level MCode patchers (`scripts/uopgen/targets/axera_mcode_patch.rb`)

`UopGen::AxeraMCodePatch` ports the pure byte-level MCode scale, zero-point, and
`reg=8` pool patchers from `onnx-simplifier/scripts/axera/tiny_emit.py`:

- `find_scale_words`, `minmax_scale`, `emit_neg`
- `patch_mul_scales`, `patch_mul_output_quad`, `patch_output_quad`, `patch_site_a`, `patch_reshape_gather_scales`
- `matmul_a_quad_form`, `patch_matmul_a_scale` (refuses 0x42/0x43 form-crossing edits)
- `patch_mul_zp_x`, `patch_conv_zp_x`, `bank81_field192_operand`, `emit_matmul_reg8_quad`

Test: `tests/uop/axera/run_mcode_patch.sh`.
