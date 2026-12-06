- CUDA device code: a 1- or 2-byte integer load is not sign- or zero-extended a second time after the load that already
  extended it. ptxas then merges flash attention's 2-byte shared-memory reads of `KQ` into wider ones; its tile kernels
  for a head size of 256 are up to 5% smaller.
