// cuda_fp8.h for lib/vulkan: the names, for host code that only has to parse device functions. The device code has the prelude's.
#ifndef NFCXX_VULKAN_CUDA_FP8_H
#define NFCXX_VULKAN_CUDA_FP8_H
#include <cuda_fp16.h>

typedef unsigned char __nv_fp8_storage_t;
typedef unsigned short __nv_fp8x2_storage_t;
enum __nv_fp8_interpretation_t { __NV_E5M2, __NV_E4M3 };
enum __nv_saturation_t { __NV_NOSAT, __NV_SATFINITE };
#endif
