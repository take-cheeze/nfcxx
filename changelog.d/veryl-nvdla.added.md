- C++ to Veryl: an NVDLA-style int8 direct convolution (`tests/veryl/nvdla/`) with bias, multiplier, shift, ReLU and saturation on
  the memory layouts of `nv_small`, 8 to 32 products a cycle. Checked in Verilator only, not on a board
  (docs/notes/veryl-nvdla.md).
