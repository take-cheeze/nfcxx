- The int8 digit classifier runs in the LiteX SoC of the Tang Nano 20K, from images in the SDRAM: 3521 cycles (73 us) an image with
  its copies, 430,000 or more on the SoC's CPU, and onnxruntime's answers (`MNIST=DIR` for `tests/veryl/litex/run.sh`). Memories of
  LiteX kernels are only as deep as the kernel needs; `docs/notes/veryl-fpga.md`.
