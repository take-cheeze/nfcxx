- CUDA: a `static __device__ __constant__ const` array no longer fails the device compile, nor does a static const
  aggregate with a `false` field among its zeros, or an `=` in a comment of a template kernel's parameter list.
