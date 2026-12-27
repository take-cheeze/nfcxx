- The convolution of `tests/veryl/nvdla` can compute two lines of a depthwise 3x3 output at a time (`second`, `Layer::two`): 4 steps for two outputs, not 6. MobileNetV2 on a
  Tang Nano 20K takes 6,486,608 cycles, not 6,640,037. For the room the SoC has the `minimal` VexRiscv on the board, and `tests/veryl/litex/runs.cpp` makes the list of
  runs on the host.
- `scripts/veryl-dsp-registers.rb` puts the flip-flops behind a multiplier into its DSP block, in a netlist of Yosys; the SoC of `tests/veryl/litex` uses it.
