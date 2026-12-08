# Axera AX650 `pulsar2 llm_build` Weight Encoder (`scripts/uopgen/targets/axera_llm_weights.rb`)

`UopGen::AxeraLLMWeights` ports the `pulsar2 llm_build` binary weight encoder
and decoder from `onnx-simplifier/scripts/axera/llm_build_dtype_analysis.py`
for all six validated weight types (`s4`, `s8`, `fp16`, `bf16`, `fp8_e4m3`,
`fp8_e5m2`):

- `quantize_int`, `round_float_val`
- `s8_offset`, `s4_offset`, `float_offset`, `column_blocks` (544-column splits)
- `encode_block`, `decode_block`, `encode_matrix`, `dedup_blocks`

Test: `tests/uop/axera/run_llm_weights.sh`.
