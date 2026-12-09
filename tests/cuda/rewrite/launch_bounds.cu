// __launch_bounds__ in the device unit: the arguments go to the first statement of the kernel's body as a call of
// __nfcxx_launch_bounds with enumerators (so the front end folds them per instance), which pathb-ptx-emit writes as the
// entry's .maxntid and .minnctapersm. A forward declaration and a macro body keep only the removal.
#include <cuda_runtime.h>

#define NTHREADS(D) ((D) / 2)
#define BOUNDS __launch_bounds__(64)

static constexpr __host__ __device__ int nthreads_for(int d) { return d < 128 ? d : 128; }

template <int D, int ncols>
__global__ void __launch_bounds__(NTHREADS(D), ncols > 1 ? 2 : 1) scale(const float *x, float *y) {
  y[threadIdx.x] = x[threadIdx.x] * D;
}

template <int D>
__launch_bounds__(nthreads_for(D))
static __global__ void copy(const float *x, float *y);

template <int D>
__launch_bounds__(nthreads_for(D))
static __global__ void copy(const float *x, float *y) {
  y[threadIdx.x] = x[threadIdx.x];
}

int main() {
  float *x = 0, *y = 0;
  scale<256, 2><<<1, 128>>>(x, y);
  copy<64><<<1, 64>>>(x, y);
  return 0;
}
