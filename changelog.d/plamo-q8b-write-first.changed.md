- `tools/hexagon-llm/plamo3`: by default `export_q8b.py` writes each layer's new keys and values into the cache first and
  attends over the 256 slots alone, and sums the q/k norms' `x^2 / 128 + eps / 128` so the norm ends in a plain sum. The
  mask input is now over the slots after the writes (`[rows, 256]`); `run_q8b.py` converts its mask (`slot_mask`), and
  takes `--block-mask` for programs exported with `--split-scores` or `--concat-attn`. Single-sentence decode on the Q8B:
  0.105 -> 0.095 s/token (device 0.101 -> 0.092 s a pass), with the same output tokens.
