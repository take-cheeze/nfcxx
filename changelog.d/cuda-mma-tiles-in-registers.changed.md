- CUDA device code: flash attention's mma (tensor-core) kernel keeps its per-thread tiles in registers. Struct slots up
  to 256 bytes (was 32) are scalarized, including arrays built by `__cxa_vec_ctor`, objects zeroed by `memset`, and
  words written by inline asm outputs, and a `#pragma unroll` loop whose bound is a constant local (`k0_stop`) is
  unrolled. The batched FLASH_ATTN_EXT cases of llama.cpp's test-backend-ops run 4-8x faster (RTX 5050).
