- CUDA: float4 and float2 members are read and written as one vector access, constants through `ld.const`, unused atomics are reductions,
  64-bit index arithmetic is 32-bit where only the low half is used, and half2 compares are one instruction. Checks in kernels with warp-wide
  operations end a thread with a fault instead of a `trap`, which made ptxas guard every later shuffle.
