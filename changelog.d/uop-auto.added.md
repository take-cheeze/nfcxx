- `scripts/uopgen` has `--auto` (Hexagon): per kernel, the double-buffered copies (`--overlap=dma`) for a reduction and `l2fetch`
  (`--prefetch`) for the other kernels, with operands staged in VTCM as with `--vtcm`; `--dma` still picks the engine. On a V68 cDSP
  `--auto --dma=udma` is as fast as the fastest single option in each benchmark case, matmuls and elementwise alike.
