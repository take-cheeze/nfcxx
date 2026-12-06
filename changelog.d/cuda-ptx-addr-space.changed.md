- CUDA device code: the PTX emitter infers which pointers point into `__shared__` memory (through inlined callees'
  pointer parameters, locals and merges) and accesses them with `ld.shared`/`st.shared` on 32-bit shared addresses
  (ptxas's `LDS`/`STS`), and pointers derived from a kernel's pointer parameters with `ld.global`/`st.global`.
  llama.cpp's `flash_attn_tile` kernels for a head size of 256 are 2 to 9% smaller (6.8K SASS instructions from 7.4K
  for 2 columns).
