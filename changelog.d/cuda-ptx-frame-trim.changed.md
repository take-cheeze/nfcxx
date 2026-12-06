- CUDA device code: a kernel's local memory (`__local_depot`) holds only the locals whose address is used; the ones the
  PTX emitter keeps in registers take no bytes. llama.cpp's `flash_attn_tile` kernels for a head size of 256 use 96 to
  224 bytes of stack per thread, from 8.5 to 8.9 KB.
