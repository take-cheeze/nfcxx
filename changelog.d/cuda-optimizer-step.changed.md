- CUDA: `__nv_cvt_float2_to_fp8x2` and `__nv_cvt_fp8x2_to_halfraw2` are the hardware's conversions from sm_89 on; a cheap `c ? a : b` is a
  select, or an integer min or max, and no branch; `(e + 127) << 23` and a signed byte of a word are one instruction. A kernel whose blocks
  are one or two warps gets its register cap from the SM's four partitions (InstantGS's backward render runs 400 blocks at a time, not
  320). The playroom scene trains in 1.77 s instead of 1.93 (nvcc: 1.58).
