- CUDA device code: under `-use_fast_math` (`NFCXX_CUDA_FAST_MATH=1`) `powf` is nvcc's `__powf` (lg2.approx, a multiply,
  ex2.approx; no branches). A `__builtin_assume`'s warp trap is placed at the end of the straight code after it, so the
  loads there issue before it (`NFCXX_CUDA_ASSUME_SINK=0` keeps it in place). A function's local depot goes when only
  dead address computations read it (`NFCXX_CUDA_DEAD_FRAME=0` keeps it). flash_attn_ext_vec (head size 64) issues its
  Q loads early as nvcc's and has no stack. Opt-in: `NFCXX_CUDA_HOIST_PARTS=1` moves an element address's 64-bit part
  made inside an `if` up before it, so the next `if`'s address reuses it (fewer SASS instructions, measured slower).
