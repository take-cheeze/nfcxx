- `scripts/uopgen --vtcm` stages a reduction's operand in chunks along the reduced axis (the rows of `B` along `k`), about
  `--vtcm-chunk=BYTES` (default 256 KB) each, two in VTCM at a time: the next chunk is copied while the loops compute on this one,
  and a `B` larger than the VTCM is staged all the same. On a V68 cDSP a `[16,4096] @ [4096,256]` int32 matmul (4 MB `B`, 2 MB of
  VTCM) runs 11× faster than plain HVX; the K×8 one goes from 628 to 612 µs, within 3% of its loops without any copy.
