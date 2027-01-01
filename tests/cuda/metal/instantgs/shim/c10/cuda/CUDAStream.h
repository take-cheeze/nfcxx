// InstantGS on Metal (docs/notes/cuda-metal.md): PyTorch's CUDA stream, of which there is one here
#pragma once
#include <cuda_runtime.h>
#include <c10/cuda/CUDAFunctions.h>
namespace c10::cuda {
struct CUDAStream {
  cudaStream_t stream() const { return nullptr; }
  operator cudaStream_t() const { return nullptr; }
};
inline CUDAStream getCurrentCUDAStream(int = -1) { return {}; }
}
