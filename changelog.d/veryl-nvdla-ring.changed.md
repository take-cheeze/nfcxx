- The input's memory of the NVDLA-style module (`tests/veryl/nvdla`) is a ring: `conv()` takes an atom's place modulo `FEATURES`. A strip of
  a depthwise layer, or of one with 8 channels or less, loads only the lines that the strip before it does not have. MobileNetV2 on a Tang
  Nano 20K: 7.49 million cycles an image, not 7.60. The simulation of `tests/veryl/litex/run.sh` with a CPU ends after 400 million cycles, not
  200: the first sixth of the layers needed 196 million before this and 228 with it.
