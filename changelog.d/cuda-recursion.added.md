- CUDA device code: recursive functions, self and mutual, lowered to PTX `.func` calls. Their call depth is not known
  at build time, so a deep recursion needs `cudaLimitStackSize`.
