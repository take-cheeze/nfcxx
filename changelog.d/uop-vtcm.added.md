- `scripts/uopgen` has `--vtcm[=MIN_BYTES]` (Hexagon): an operand that every outer iteration of a kernel reads whole by vector loads
  (the `B` of a matmul), of at least 256 KB by default, is copied once into the caller's VTCM (`nfcuop_set_vtcm`) and read from there;
  without VTCM the program computes the same from DDR. On a V68 cDSP a `[16,1024] @ [1024,256]` int32 matmul runs 3.1× faster than
  plain HVX with `--dma=udma --vtcm`. `tests/hexagon/flatlink.rb` links a predicated store of an extended immediate (`R_HEX_6_X`).
