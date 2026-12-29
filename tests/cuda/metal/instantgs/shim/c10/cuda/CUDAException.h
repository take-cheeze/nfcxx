// InstantGS on Metal: C10_CUDA_CHECK over nfcxx's runtime
#pragma once
#include <c10/util/Exception.h>
#include <cuda_runtime.h>
#define C10_CUDA_CHECK(EXPR)                                                \
  do {                                                                      \
    const cudaError_t nfcxx_status = (EXPR);                                \
    TORCH_CHECK(nfcxx_status == cudaSuccess, cudaGetErrorString(nfcxx_status)); \
  } while (0)
