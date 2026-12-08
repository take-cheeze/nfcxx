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

## Running it

`tests/uop/axera/run.sh` runs `ruby tests/uop/axera/test_axera.rb` and builds/runs `tests/uop/test_axera.cpp`.

## Not covered

- Full `.axmodel` binary template patching (1,925 `.axmodel.gz` fixtures in `onnx-simplifier/scripts/axera/fixtures/`) and `AXCL` device execution remain in `onnx-simplifier` until `nfcuop` adds `QuantizeLinear`/`DequantizeLinear` and a fixture fetch script.
