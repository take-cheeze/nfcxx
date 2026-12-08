# Hexagon V69 HMX QDQ Conv Planners (`scripts/uopgen/targets/hmx_qconv.rb`)

`UopGen::HMXQConv` ports the V69 HMX QDQ 1×1 and k×k convolution parameter
packer and flat-padded crouton geometry planner from `onnxsim/tinygrad`
(`test/external/dsp/hand/hmx/hmx_qconv.h` and `hmx_qconv3.h`):

- `qc_pack_params`: computes `QC_FAST` column tables and `QC_EXACT` 4-plane
  tables + HVX requantization parameters (`L`, `bm`, `F`, `half`, `mask`, `win`)
  including near-dead column handling.
- `qc_geom`, `qc_geom_pix`, `qc_geom_bytes`, `qc_flat_pack`, `qc_flat_unpack`:
  flat-padded 64-pixel crouton buffer layout for im2col-free `3×3`/`k×k` conv.
- `qc_pack_wk`: packs ONNX `[N, C, k, k]` int8 weights into tap-major k-major
  and HMX `:deep` 2 KB weight blocks.

Test: `tests/uop/hmx/run_qconv.sh`.
