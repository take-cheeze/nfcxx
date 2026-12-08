# Axera AX650 Conv Bit-Permutation Learner & Requant Emitter (`scripts/uopgen/targets/axera_conv_learn.rb`)

`UopGen::AxeraConvLearn` ports the k-sample Conv weight-table bit-permutation
solver and bias-aware requantization block emitter from `onnx-simplifier`
(`scripts/axera/emitter.py` and `conv_bias_requant.py`):

- `learn`, `collisions`, `emit_table`: recovers exact code-bit origins across
  arbitrary sample counts `k` using Ruby arbitrary-precision bit signatures.
- `conv_codes_and_scales`, `requant_block_with_bias`, `emit_conv_table`:
  per-channel symmetric INT8 Conv weights + `[bias_term, m]` float32 requant block.

Test: `tests/uop/axera/run_conv_learn.sh`.
