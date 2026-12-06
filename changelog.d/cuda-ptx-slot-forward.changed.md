- CUDA device code: the PTX emitter forwards the integer constant a store puts in a local scalar (one whose address is
  not taken) to the loads that follow on the same path, and folds what is computed from it, so an index such as
  flash attention's `jc = jc0 + jc1` is a constant and the per-thread arrays it indexes (`VKQ`, `KQ_max`, `KQ_sum`,
  `KQ_acc`) live in registers. A `#pragma unroll` loop whose body breaks out or continues is unrolled too. llama.cpp's
  `flash_attn_tile` kernels for a head size of 256 are 18 to 31% smaller (7.4K SASS instructions from 10.1K for 2
  columns).
