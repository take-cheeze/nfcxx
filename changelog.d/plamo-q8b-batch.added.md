- `tools/hexagon-llm/plamo3`: decoding several sentences at once on the Q8B (`run_q8b.py --batch`, programs from
  `export_q8b.py --batch`). Each sequence owns a range of cache slots, and a pass packs one row per decoding sequence plus
  prompt rows. On 32 short ja->en sentences, 16 at a time gives 27.2 tokens/s against 7.0 one at a time, with the same
  output tokens.
