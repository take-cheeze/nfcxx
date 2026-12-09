- `tools/hexagon-llm`: host scripts for PLaMo 3 Translate 2B and Qwen3-1.7B on a Hexagon cDSP through onnx-remote, moved
  from onnxsim. PLaMo 3 gets a Radxa Dragon Q8B (V68) export and runner (`plamo3/export_q8b.py`, `plamo3/run_q8b.py`):
  8-row passes, and the LM head with a two-level argmax on the DSP. It decodes at 0.194 s/token.
