// A file that the host's compiler makes by itself: it launches a kernel by the address of its host function.
#include <cuda_runtime.h>
cudaError_t from_host(const void *kernel, int *p, int v) {
  void *args[] = {&p, &v};
  return cudaLaunchKernel(kernel, dim3(2), dim3(32), args, 0, nullptr);
}
