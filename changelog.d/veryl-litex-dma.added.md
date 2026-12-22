- C++ to Veryl in LiteX: a kernel raises an interrupt when it is done, and with `add_kernel(..., dma=True)` copies its arrays
  from and to the SoC's memory by itself. An 8x8 matrix product on the Tang Nano 20K takes 1580 cycles that way, about 2900 with
  the CPU copying.
