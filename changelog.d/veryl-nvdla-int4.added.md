- The NVDLA-style module with 4 kernels at a time (`docs/notes/veryl-nvdla.md`) computes 8 kernels a step where a sum has 2 steps or more: 64
  products a cycle, not 32, and 8 depthwise kernels, not 4. A row of its weights has 64 bytes. MobileNetV2 on a Tang Nano 20K: 10.9 million
  cycles an image, not 16.8, and ResNet-8 0.30 million, not 0.50. The SoC with 4 kernels at a time has LiteX's `lite` VexRiscv and asks for
  54 MHz (`CPU_VARIANT`, `CLOCK`), so that every seed can be placed and is fast enough: 202 ms and 5.5 ms.
