- CUDA device code is faster: half conversions are single instructions, references to locals and partial struct
  copies no longer keep locals in memory, byval kernel parameters are read in place, divisions by a power of two are
  shifts, `#pragma unroll` loops of constant trip count unroll more often (counting down, shifting, with a `switch`),
  per-thread arrays stay in registers in more cases, and aligned copies use vector loads. The driver lets ptxas contract
  multiply-adds (`NFCXX_CUDA_FMAD=0` turns it off), maps nvcc's `-use_fast_math` to `NFCXX_CUDA_FAST_MATH=1`, and
  `NFCXX_CUDA_CHECKS=0` drops device null and bounds checks. The kernel lookup at each launch is a hash lookup.
