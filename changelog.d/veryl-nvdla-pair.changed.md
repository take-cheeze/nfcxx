- A 1x1 layer on the NVDLA-style module (`tests/veryl/nvdla`) and the depthwise layer behind it take turns, 8 channels at a time, and what is
  between them goes from the module straight into its input's memory (`Pair` in `driver.h`, `into` of `add_kernel` in `scripts/veryl_litex.py`),
  not to the SDRAM and back. MobileNetV2 on a Tang Nano 20K copies 3.35 million words an image, not 5.18, and takes 7,078,468 cycles, not 7,461,650.
