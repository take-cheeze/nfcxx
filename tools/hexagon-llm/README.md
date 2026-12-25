# LLMs on a Hexagon cDSP through onnx-remote

Host-side scripts that export decoder LLMs as row-block ONNX programs, compile them with the tinygrad fork
(`onnxsim/tinygrad`, `examples/dsp_graph_onnx.py`) and decode with them on `onnx-remote-hexagon-worker`. The worker's sources
are onnxsim's `tools/onnx-remote`. These scripts used to live in onnxsim's `scripts/android/tinygrad_hexagon_bridge` and
`scripts/axera`.

- `plamo3/`: PLaMo 3 Translate 2B on the Radxa Dragon Q8B (V68, 0.194 s/token) and a Xiaomi 12S (V69).
- `qwen3/`: Qwen3-1.7B on the Radxa Dragon Q8B, built with the fork or, faster, with nfcxx alone.
- `common/`: what both use (and `../npu-zenpu/plamo3`, PLaMo 3 on the Intel NPU):
  - `onnx_remote_client.py`: a copy of onnxsim's dependency-free wire-protocol client.
  - `plamo3_onnx.py`, `plamo3_reference.py`, `llm_reference.py`: graph builders and NumPy references.
  - `decoder_onnx.py`: any Llama-style checkpoint `llm_reference.py` reads (Llama, Qwen2, Qwen3) as standard ONNX for
    `compile_nfcxx.rb`; sizes, q / k norms, biases and key heads come from the checkpoint. `test_decoder_onnx.py` checks six
    structures against the float32 reference (onnxruntime) and that nfcxx lowers them.
  - `plamo3_gptq.py`: group-wise int4 GPTQ.
  - `compile_v69.sh`: the onnx-remote-compiler command (builds with the tinygrad fork).
  - `compile_nfcxx.rb`: the same command with nfcxx's own code generator (`docs/notes/uop-onnx-dsp.md`), for models
    onnxsim has simplified and for `decoder_onnx.py`'s and `plamo3/export_q8b.py --std`'s.
  - `check_outputs.py`: compares a runner's dumped outputs with onnxruntime.
  - `board_low_latency.sh`: run as root on the Radxa Dragon Q8B after the worker starts. It keeps one CPU out of deep idle
    for the worker and the cDSP's reply interrupt, which cuts about 2 ms from each FastRPC call (`plamo3/README.md`).

The scripts need numpy and onnx (onnxruntime for the checks). Each one puts `common/` on `sys.path` itself.
