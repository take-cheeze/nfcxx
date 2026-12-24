- The LiteX SoC of the Tang Nano 20K runs at 63 MHz with the NVDLA-style module, not 48 (`CLOCK=N` for `tests/veryl/litex/run.sh`): MobileNetV2
  takes 0.27 s an image, not 0.35. The SDRAM gets a clock 7/8 of a cycle late, since LiteX's half a cycle left too little time for what is read
  (`docs/notes/veryl-fpga.md`).
