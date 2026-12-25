- `render_cuda` and `CudaModule` (`lib/uop/nfcuop_cuda.hpp`, `docs/notes/uop-cuda.md`): UOp graphs as CUDA kernels, compiled by nfcxx or
  nvcc and run on an NVIDIA GPU. Elementwise nodes are fused, stencils share their loads, and a stencil over computed values goes through
  the shared memory of the block. The gradient of an SSIM loss written as a graph is one kernel, 1.7 times the time of a hand-tuned one
  with nvcc and 2.3 times with nfcxx (`tests/uop/cuda/run.sh`).
