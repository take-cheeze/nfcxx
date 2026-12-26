- `scripts/uopgen/targets/xdna_chain.rb` plans multi-row transformer launches for XDNA2 NPUs from an op list, a Hugging Face
  `config.json`, or a decoder's ONNX graph (`xdna_chain_onnx.rb`, ONNX Runtime GenAI's export form).
  `tools/xdna-llm/decoder_xdna.py` builds and runs Qwen3 and Llama with it; PLaMo 3's launches come from the same planner,
  with the same results as before (`docs/notes/uop-xdna-chain.md`).
