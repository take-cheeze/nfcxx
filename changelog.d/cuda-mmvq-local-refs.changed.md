- CUDA device code: llama.cpp's `mul_mat_vec_q` kernels no longer keep the `const int &` arguments of their `vec_dot_*`
  functions in local memory. A call that passes the address of a local is inlined up to four times the usual size cap
  (and past the growth cap), a pointer local that always holds the same scalar local's address is read as that address,
  and `__vsub4`, `__vcmpne4` and `__vcmpeq4` work on the whole word instead of one byte at a time. IQ2_XXS with 3
  columns (m=4096, k=14336, RTX 5050) runs in about 190 us, down from 966 us (527 us before the address-space change);
  52 instances over 13 types and 2 to 8 columns take 24.7 ms together, from 52.0 ms.
