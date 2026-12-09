- `tools/hexagon-llm/plamo3`: the Q8B build defaults to 248 KV slots, so attention spans 256 positions and its softmax is
  128-wide vector code instead of scalar loops over 88. Decoding goes from 0.194 to 0.181 s/token at the same accuracy.
  `run_q8b.py --eval-ids` now works when the device runs the LM head.
