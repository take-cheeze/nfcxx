- CUDA device code: under `-use_fast_math` (`NFCXX_CUDA_FAST_MATH=1`) `powf` is nvcc's `__powf` (lg2.approx, a multiply,
  ex2.approx; no branches). A `__builtin_assume`'s warp trap is placed at the end of the straight code after it, so the
  loads there issue before it (`NFCXX_CUDA_ASSUME_SINK=0` keeps it in place). An element address's 64-bit part made inside
  an `if` moves up before it, so the next `if`'s address reuses it (`NFCXX_CUDA_HOIST_PARTS=0` keeps it in the branch).
  flash_attn_ext_vec (head size 64): its Q loads are issued early as nvcc's, its 8 mask rows share one base; main loop
  450 to 443 SASS instructions (nvcc 444).
