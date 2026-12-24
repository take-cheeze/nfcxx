- LiteX kernels can copy over a port of their own to the SDRAM (`add_kernel(..., dma="sdram")`), a word a cycle. On the Tang Nano
  20K an 8x8 `matmul` with its arrays in the SDRAM takes 704 cycles with the copies (before 1459). `CPU=1
  tests/veryl/litex/run.sh` runs the board's firmware in Verilator with a model of the SDRAM; `docs/notes/veryl-fpga.md`.
