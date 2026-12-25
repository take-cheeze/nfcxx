- The NVDLA-style module with 4 kernels at a time (`docs/notes/veryl-nvdla.md`) computes 8 depthwise kernels a step, and 8 of any kind if their weights
  have 4 bits. `scripts/onnx-nvdla.rb` uses that where all weights of a layer are from -8 to 7, and `tests/veryl/nvdla/quantize.py` makes such
  layers with GPTQ. MobileNetV2 on a Tang Nano 20K at 63 MHz: 231 ms with int8, 205 ms with 4 bits in the 9 largest layers, 161 ms with 4 bits in all 1x1
  layers, not 266. The SoC with 4 kernels at a time has LiteX's `lite` VexRiscv and asks for 60 MHz (`CPU_VARIANT`, `CLOCK`), so that every seed
  can be placed and is fast enough: 242, 215 and 169 ms.
