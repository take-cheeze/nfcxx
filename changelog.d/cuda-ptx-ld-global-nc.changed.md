- CUDA device code: a kernel's `const T *__restrict__` parameters are read with `ld.global.nc` (the read-only data cache),
  as nvcc reads them. This includes the pointers made from them and the parameters of inlined helpers that receive them.
  The front end marks such a parameter `(noalias-ro)` in the IR of a device unit. `NFCXX_CUDA_NC=0` (`pathb-ptx-emit
  --nc=off`) turns it off. On an RTX 2060 it does not change llama.cpp's MUL_MAT timings, even with every load of
  `mul_mat_vec_q` read-only. llama.cpp's hot kernels put `__restrict__` on locals, which this change does not cover.
