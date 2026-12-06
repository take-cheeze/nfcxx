- CUDA device code: the null checks of the device code (on by default, `NFCXX_CUDA_CHECKS=0` turns them off) are left
  out for pointers that cannot be null: the address of a local or of a module object, and pointers computed from one,
  including a lambda's by-reference captures. llama.cpp's `flash_attn_tile` kernels for a head size of 256 have no
  null checks left and are 2 to 9% smaller (6.4K SASS instructions from 6.7K for 2 columns).
