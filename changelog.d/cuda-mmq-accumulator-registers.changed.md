- CUDA device code: llama.cpp's mmq kernels keep their accumulator (`float sum[64]`) in registers for every quantization
  type, not only q4_0 and q8_0. The IR inliner takes a GPU callee over its size cap where the call passes the address of a
  local array or struct (the tile type's vec_dot), a `#pragma unroll` loop whose counter indexes such a slot is
  unrolled whatever its size, and so is a loop whose `int` counter is compared with a `size_t` (`ksc < sizeof(int)`). Batched MUL_MAT for iq1_s, q4_K, iq2_s, q6_K and the other affected types runs 2-4x faster.
