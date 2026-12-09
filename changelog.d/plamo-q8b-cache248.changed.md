- `tools/hexagon-llm/plamo3`: the Q8B build attends to the 256-slot cache and the pass's own 8 keys as two score
  matrices that share one softmax, with no concat. The K cache is kept as `[nkv, hd, C]`. With the tinygrad fork's
  row-reduction fix (onnxsim/tinygrad#20), decoding goes from 0.194 to 0.153 s/token at the same accuracy.
  `--concat-attn` builds the earlier form. `run_q8b.py --eval-ids` works when the device runs the LM head, and
  `--no-chain --detail` reports every program's kernels.
