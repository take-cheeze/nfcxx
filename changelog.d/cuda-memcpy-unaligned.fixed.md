- CUDA: a `memcpy` between a scalar and memory of a smaller alignment (`memcpy(&word, bytes, 4)`) is done in pieces of that alignment; it was
  one access, which faults with "misaligned address" (llama.cpp's q5_0 GET_ROWS).
