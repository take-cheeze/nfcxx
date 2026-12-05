- CUDA device code: a 16-byte aligned copy into a local array (llama.cpp's `ggml_cuda_memcpy_1<16>`) is one vector load
  instead of a load per field; flash attention's decode kernel is about 19% faster.
