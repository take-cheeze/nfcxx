# Axera AX650 NPU lowering (`nfcuop`)

`lib/uop/nfcuop_axera.hpp` ports the Pulsar-free AX650 NPU codegen components from `onnx-simplifier/scripts/axera/` onto `nfcuop`:

- `plan_axera(roots)` lowers a UOp graph into `AxeraSchedule` (`ScheduleIR` JSON schema v1, matching `schedule_ir.py` and `graph_generator.py`) with 64-byte aligned arena allocations (`nfcuop_arena.hpp`), enforcing AX650 constraints (static shapes, two live same-shape inputs for `Add`/`Sub`/`Mul`/`Div`, no constant or broadcast binary operands).
- `axera_codes_of` and `axera_llm_codes_of` implement per-channel symmetric INT8 weight quantization and `pulsar2 llm_build` quantization (`emitter.py`).
- `axera_relu_tile_words` and `axera_elementwise_two_input_params` implement the `npu_params` DMA tile-table and Q15 scale-ratio header predictors (`dma_tile_predict.py`, `add_tile_predict.py`, `elementwise_two_input_tile_predict.py`), including CPython `set` iteration order for tiled offsets.
- `axera_transpose_tile_words` predicts the `npu_params` tile table for tiled `Transpose` (`transpose_tiled_params.py`).
- `axera_short_unit_decode` / `axera_short_unit_encode` implement the AX650 MCode short-unit LZ77 codec within Pulsar2's native envelope (`short_unit_codec.py`).
- `axera_mcode_parse_manifest`, `axera_mcode_check_manifest`, and `AxeraMCodeProgram` implement FlatBuffers tail-table segment parsing, compressed-segment validation, and instruction-record building (`mcode.py`, `mcode_builder.py`).
- `axera_elementwise_teng_floats` computes the little-endian float32 TENG register bytes for `Relu` (`1/sx, sx`) and `Sqrt` (`1/sx, sx, sy`) (`elementwise_scale_emit.py`).

## Ruby generator (`scripts/uopgen/targets/axera.rb`)

`scripts/uopgen/targets/axera.rb` provides the pure Ruby port (CRuby 3.x stdlib only, consuming `UopGen::Graph` from `graph_json`) for fast iteration without rebuilding C++: `UopGen::Axera.plan`, `codes_of`/`llm_codes_of`, `relu_tile_words`/`two_input_params`/`transpose_tile_words`, `teng_floats`, `short_unit_decode`/`short_unit_encode`, `mcode_parse_manifest`/`mcode_check_manifest`/`mcode_relayout_segment`, `MCodeProgram`, `build_npu_graph_info`, `retarget_compose_gather_params`, `validate_template_topology`, `retarget_schedule_names`, `conv_tile_offsets`/`conv_scaffold_values`/`emit_bit_planes`, `binary_op_values`/`binary_q15_header`, `matmul_scale_roles`/`matmul_retarget_lane`/`matmul_npu_params`, `fit_poly_rational`/`eval_poly_rational`, `misc_op_scale_roles`/`log_lut_entries`/`reducesum_zp_stage_writes`, and `slice_npu_params`/`gather_npu_params`.

Three files under `scripts/uopgen/targets/axera/` extend the same module:

- `mcode_codec.rb` is the MCode instruction codec from `mcode.py`. `mcode_decode` splits a command-queue stream into
  records (verbs, short units, bare pairs and the 15 fixed forms in `FULL_RULE`, with the lookahead that decides
  overlaps), and `mcode_encode` writes them back byte for byte. `mcode_stream_bounds`, `mcode_nonzero_coverage`,
  `mcode_check` and `mcode_codec_violations` give the structural check, with `mcode.py`'s messages.
- `tiny_emit.rb` holds the reference-stream patchers from `tiny_emit.py`:
  - scales: `emit_neg`, `emit_add`, `patch_sub_output_scale`, `patch_mul_scales`, `patch_mul_output_quad`,
    `patch_output_quad`, `patch_site_a`, `patch_reshape_gather_scales` and `patch_matmul_a_scale` (with
    `matmul_a_quad_form`);
  - zero points: the Add, Sub and Gemm/MatMul output zero points, and `patch_mul_zp_x`/`patch_conv_zp_x`;
  - `reg=8` pools: `emit_matmul_reg8_quad`, `emit_conv_reg8_group` and `emit_gemm_reg8_group`;
  - `retarget_tail_vector`, `bank81_field192_operand` and `minmax_scale`.

  The tinygrad `trace_*` matchers are not ported: they match tinygrad's own UOp lowering, not `UopGen::Graph`.
- `fields.rb` holds the untiled Transpose field fitter (`transpose_fit`/`transpose_predict`/`transpose_score`, from
  `transpose_fields.py`) and the ReduceSum main offset block (`reducesum_main_offsets`, from `reducesum_decode.py`).

Each patch keeps `tiny_emit.py`'s limits: it rewrites one decoded field family by value, and refuses a missing or
ambiguous family. A patched stream is well-formed by the codec. That does not make it what Pulsar2 would compile;
`tiny_emit.py`'s docstrings record which patches were confirmed on an AX650N.

## Running it

`tests/uop/axera/run.sh` runs `ruby tests/uop/axera/test_axera.rb` and `ruby tests/uop/axera/test_axera_golden.rb`,
and builds and runs `tests/uop/test_axera.cpp`.

`test_axera_golden.rb` replays 416 calls recorded from the Python originals against the Ruby port. They come from
three sources:

- onnx-simplifier's own tests for these modules, run with every call logged (up to six results and three refusals
  per function);
- generated cases: the codec on one or two fixtures per op family, check counts on corrupted streams, and the
  patchers that onnx-simplifier's tests never call;
- the 20 untiled Transpose form classes, plus synthetic builds for the `ceil(C/8)` features, which no real form
  class uses.

Each case stores the Python result, or the fact that Python refused the call; byte results are stored as
SHA-256. `golden.json.gz` (59 KB) carries the 169 input streams, which are Pulsar2-compiled fixtures, patched or
not. To re-record it, run `ONNXSIM=/path/to/onnx-simplifier tests/uop/axera/golden-gen/record.sh` (needs pytest,
onnx and numpy). The output is deterministic.

The test is checked against breakage. Each of these changes fails between 2 and 32 cases: disabling the quintet
form in the tokenizer, packing float32 big-endian, and computing `C/8` without rounding up.

## Not covered

- Not ported to Ruby: the fixture-reading emitters and decoders (`elementwise_emit.py`,
  `reshape_emit.py`, `reshape_dma_emit.py`, `transpose_emit.py`, `stem_gather_compose_emit.py`,
  `binary_op_register_decode.py`, `teng2_register_decode.py`, `transpose_decode.py`, `add_cv3_decode.py`),
  `patch_scales.py`, `teng2_cluster_patch*.py`, `replay.py` and `legalize.py`. They read `.axmodel` files through
  `onnx`. They moved, in Python, to `tools/axera` with the rest of onnx-simplifier's `scripts/axera`.

- Full `.axmodel` binary template patching (1,925 `.axmodel.gz` fixtures, fetched by `tools/axera/fetch_fixtures.sh`)
  and `AXCL` device execution are in Python in `tools/axera`, not yet on `nfcuop`, which first needs
  `QuantizeLinear`/`DequantizeLinear`.
