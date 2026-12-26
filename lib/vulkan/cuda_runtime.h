// The CUDA runtime API on Vulkan, for nfcxx's Vulkan path (NFCXX_CUDA_TARGET=vulkan, docs/notes/cuda-vulkan.md). A .cu file that
// includes <cuda_runtime.h> gets this header when lib/vulkan is first on the include path; lib/cuda/nfcxx_cuda.h then runs on it
// unchanged. The functions are in lib/vulkan/runtime.cpp (build/libnfcxx_cudart_vk.so).
//
// A device pointer is a buffer device address: programs may do arithmetic on it, and only the device may read it. All streams
// share one queue, so work runs in the order it was given, whatever its stream.
#ifndef NFCXX_VULKAN_CUDA_RUNTIME_H
#define NFCXX_VULKAN_CUDA_RUNTIME_H
#include <cstddef>

#define CUDART_VERSION 12000
#define __align__(n) __attribute__((aligned(n)))
#ifndef __forceinline__
#define __forceinline__ __inline__ __attribute__((always_inline))
#endif
#ifndef __host__   // a C++ file that includes a header of the program
#define __host__
#endif
#ifndef __device__
#define __device__
#endif

// The vector types, with CUDA's alignment.
#define NFCXX_VK_VECTORS(T, N, A2, A4)                                                                   \
  struct N##1 { T x; };                                                                                  \
  struct __align__(A2) N##2 { T x, y; };                                                                 \
  struct N##3 { T x, y, z; };                                                                            \
  struct __align__(A4) N##4 { T x, y, z, w; };                                                           \
  inline N##1 make_##N##1(T x) { return N##1{x}; }                                                       \
  inline N##2 make_##N##2(T x, T y) { return N##2{x, y}; }                                               \
  inline N##3 make_##N##3(T x, T y, T z) { return N##3{x, y, z}; }                                       \
  inline N##4 make_##N##4(T x, T y, T z, T w) { return N##4{x, y, z, w}; }
NFCXX_VK_VECTORS(signed char, char, 2, 4)
NFCXX_VK_VECTORS(unsigned char, uchar, 2, 4)
NFCXX_VK_VECTORS(short, short, 4, 8)
NFCXX_VK_VECTORS(unsigned short, ushort, 4, 8)
NFCXX_VK_VECTORS(int, int, 8, 16)
NFCXX_VK_VECTORS(unsigned int, uint, 8, 16)
NFCXX_VK_VECTORS(long, long, 16, 16)
NFCXX_VK_VECTORS(unsigned long, ulong, 16, 16)
NFCXX_VK_VECTORS(long long, longlong, 16, 16)
NFCXX_VK_VECTORS(unsigned long long, ulonglong, 16, 16)
NFCXX_VK_VECTORS(float, float, 8, 16)
NFCXX_VK_VECTORS(double, double, 16, 16)
#undef NFCXX_VK_VECTORS

struct dim3 {
  unsigned int x, y, z;
  constexpr dim3(unsigned int vx = 1, unsigned int vy = 1, unsigned int vz = 1) : x(vx), y(vy), z(vz) {}
  constexpr dim3(uint3 v) : x(v.x), y(v.y), z(v.z) {}
  constexpr operator uint3() const { return uint3{x, y, z}; }
};

// The values are CUDA's.
typedef enum cudaError {
  cudaSuccess = 0,
  cudaErrorInvalidValue = 1,
  cudaErrorMemoryAllocation = 2,
  cudaErrorInitializationError = 3,
  cudaErrorInvalidDeviceFunction = 98,
  cudaErrorNoDevice = 100,
  cudaErrorInvalidDevice = 101,
  cudaErrorInvalidKernelImage = 200,
  cudaErrorInvalidResourceHandle = 400,
  cudaErrorInvalidSymbol = 500,
  cudaErrorNotReady = 600,
  cudaErrorLaunchFailure = 719,
  cudaErrorCooperativeLaunchTooLarge = 720,
  cudaErrorNotSupported = 801,
  cudaErrorUnknown = 999
} cudaError_t;
typedef enum cudaMemoryType {
  cudaMemoryTypeUnregistered = 0,
  cudaMemoryTypeHost = 1,
  cudaMemoryTypeDevice = 2,
  cudaMemoryTypeManaged = 3
} cudaMemoryType;
typedef struct cudaPointerAttributes {
  cudaMemoryType type;
  int device;
  void *devicePointer, *hostPointer;
} cudaPointerAttributes;
typedef enum cudaMemcpyKind {
  cudaMemcpyHostToHost = 0,
  cudaMemcpyHostToDevice = 1,
  cudaMemcpyDeviceToHost = 2,
  cudaMemcpyDeviceToDevice = 3,
  cudaMemcpyDefault = 4
} cudaMemcpyKind;
typedef enum cudaFuncAttribute {
  cudaFuncAttributeMaxDynamicSharedMemorySize = 1,
  cudaFuncAttributePreferredSharedMemoryCarveout = 2
} cudaFuncAttribute;
typedef struct cudaFuncAttributes {
  size_t sharedSizeBytes, constSizeBytes, localSizeBytes;
  int maxThreadsPerBlock, numRegs, ptxVersion, binaryVersion, cacheModeCA, maxDynamicSharedSizeBytes, preferredShmemCarveout;
} cudaFuncAttributes;
typedef enum cudaDeviceAttr { cudaDevAttrMaxThreadsPerBlock = 1, cudaDevAttrMultiProcessorCount = 16 } cudaDeviceAttr;

typedef struct nfcxx_vk_stream *cudaStream_t;
typedef struct nfcxx_vk_event *cudaEvent_t;
typedef struct nfcxx_vk_library *cudaLibrary_t;
typedef struct nfcxx_vk_kernel *cudaKernel_t;
typedef struct nfcxx_vk_graph *cudaGraph_t;
typedef struct nfcxx_vk_node *cudaGraphNode_t;
typedef struct nfcxx_vk_exec *cudaGraphExec_t;

enum cudaLaunchAttributeID { cudaLaunchAttributeDefault = 0, cudaLaunchAttributePriority = 1, cudaLaunchAttributeCooperative = 2 };
typedef struct cudaLaunchAttribute {
  enum cudaLaunchAttributeID id;
  union {
    int cooperative;
    int priority;
  } val;
} cudaLaunchAttribute;
typedef struct cudaLaunchConfig_t {
  dim3 gridDim, blockDim;
  size_t dynamicSmemBytes;
  cudaStream_t stream;
  cudaLaunchAttribute *attrs;
  unsigned int numAttrs;
} cudaLaunchConfig_t;
typedef struct cudaKernelNodeParams {
  void *func;
  dim3 gridDim, blockDim;
  unsigned int sharedMemBytes;
  void **kernelParams;
  void *extra;
} cudaKernelNodeParams;
typedef enum cudaKernelNodeAttributeID { cudaKernelNodeAttributePriority = cudaLaunchAttributePriority } cudaKernelNodeAttributeID;
typedef union cudaKernelNodeAttrValue { int cooperative; int priority; } cudaKernelNodeAttrValue;

#define cudaHostAllocDefault 0u
#define cudaHostAllocPortable 1u
#define cudaHostAllocMapped 2u
#define cudaHostAllocWriteCombined 4u
#define cudaEventDefault 0u
#define cudaEventDisableTiming 2u
#define cudaStreamNonBlocking 1u
#define cudaGraphInstantiateFlagUseNodePriority 8u

extern "C" {
const char *cudaGetErrorString(cudaError_t error);
const char *cudaGetErrorName(cudaError_t error);
cudaError_t cudaGetLastError(void);
cudaError_t cudaPeekAtLastError(void);

cudaError_t cudaGetDeviceCount(int *count);
cudaError_t cudaGetDevice(int *device);
cudaError_t cudaSetDevice(int device);
cudaError_t cudaDeviceSynchronize(void);
cudaError_t cudaDeviceGetAttribute(int *value, cudaDeviceAttr attr, int device);
cudaError_t cudaDeviceGetStreamPriorityRange(int *least, int *greatest);
cudaError_t cudaMemGetInfo(size_t *free_bytes, size_t *total);

cudaError_t cudaMalloc(void **p, size_t size);
cudaError_t cudaFree(void *p);
cudaError_t cudaHostAlloc(void **p, size_t size, unsigned int flags);
cudaError_t cudaHostGetDevicePointer(void **device, void *host, unsigned int flags);
cudaError_t cudaFreeHost(void *p);
cudaError_t cudaMemcpy(void *dst, const void *src, size_t count, cudaMemcpyKind kind);
// Memory that this runtime did not allocate is cudaMemoryTypeUnregistered.
cudaError_t cudaPointerGetAttributes(cudaPointerAttributes *attr, const void *p);
cudaError_t cudaMemset(void *p, int value, size_t count);

cudaError_t cudaStreamCreate(cudaStream_t *stream);
cudaError_t cudaStreamCreateWithFlags(cudaStream_t *stream, unsigned int flags);
cudaError_t cudaStreamDestroy(cudaStream_t stream);
cudaError_t cudaStreamSynchronize(cudaStream_t stream);
cudaError_t cudaStreamQuery(cudaStream_t stream);
cudaError_t cudaStreamWaitEvent(cudaStream_t stream, cudaEvent_t event, unsigned int flags = 0);
cudaError_t cudaEventCreate(cudaEvent_t *event);
cudaError_t cudaEventCreateWithFlags(cudaEvent_t *event, unsigned int flags);
cudaError_t cudaEventRecord(cudaEvent_t event, cudaStream_t stream = nullptr);
cudaError_t cudaEventQuery(cudaEvent_t event);
cudaError_t cudaEventSynchronize(cudaEvent_t event);
cudaError_t cudaEventElapsedTime(float *ms, cudaEvent_t start, cudaEvent_t end);
cudaError_t cudaEventDestroy(cudaEvent_t event);

cudaError_t cudaLibraryLoadData(cudaLibrary_t *lib, const void *image, void *jit_opts, void *jit_vals, unsigned num_jit,
                                void *lib_opts, void *lib_vals, unsigned num_lib);
cudaError_t cudaLibraryGetKernel(cudaKernel_t *kernel, cudaLibrary_t lib, const char *name);
cudaError_t cudaLibraryGetGlobal(void **address, size_t *bytes, cudaLibrary_t lib, const char *name);
cudaError_t cudaLibraryUnload(cudaLibrary_t lib);

cudaError_t cudaFuncGetAttributes(cudaFuncAttributes *attr, const void *func);
cudaError_t cudaKernelSetAttributeForDevice(cudaKernel_t kernel, cudaFuncAttribute attr, int value, int device);
cudaError_t cudaOccupancyMaxActiveBlocksPerMultiprocessor(int *blocks, const void *func, int block_size, size_t smem);
// A kernel is named by its cudaKernel_t or, once it is registered, by the address of its host function.
void nfcxx_vk_register_kernel(const void *host, cudaKernel_t kernel);
// Its mangled name (cuFuncGetName's work), null when it is no kernel.
const char *nfcxx_vk_kernel_name(const void *func);
cudaError_t cudaLaunchKernelExC(const cudaLaunchConfig_t *cfg, const void *func, void **args);
cudaError_t cudaLaunchKernel(const void *func, dim3 grid, dim3 block, void **args, size_t smem, cudaStream_t stream);
cudaError_t cudaLaunchCooperativeKernel(const void *func, dim3 grid, dim3 block, void **args, size_t smem, cudaStream_t stream);

cudaError_t cudaGraphCreate(cudaGraph_t *graph, unsigned int flags);
cudaError_t cudaGraphDestroy(cudaGraph_t graph);
cudaError_t cudaGraphAddKernelNode(cudaGraphNode_t *node, cudaGraph_t graph, const cudaGraphNode_t *deps, size_t count,
                                   const cudaKernelNodeParams *params);
cudaError_t cudaGraphKernelNodeSetParams(cudaGraphNode_t node, const cudaKernelNodeParams *params);
cudaError_t cudaGraphKernelNodeSetAttribute(cudaGraphNode_t node, cudaKernelNodeAttributeID attr, const cudaKernelNodeAttrValue *value);
cudaError_t cudaGraphInstantiate(cudaGraphExec_t *exec, cudaGraph_t graph, unsigned int flags = 0);
cudaError_t cudaGraphExecKernelNodeSetParams(cudaGraphExec_t exec, cudaGraphNode_t node, const cudaKernelNodeParams *params);
cudaError_t cudaGraphLaunch(cudaGraphExec_t exec, cudaStream_t stream);
cudaError_t cudaGraphExecDestroy(cudaGraphExec_t exec);
}

// The calls that CUDA has per stream, in the one order that every stream has here.
inline cudaError_t cudaMallocAsync(void **p, size_t size, cudaStream_t) { return cudaMalloc(p, size); }
inline cudaError_t cudaFreeAsync(void *p, cudaStream_t) { return cudaFree(p); }
extern "C" cudaError_t cudaMemcpyAsync(void *dst, const void *src, size_t count, cudaMemcpyKind kind, cudaStream_t stream = nullptr);
extern "C" cudaError_t cudaMemsetAsync(void *p, int value, size_t count, cudaStream_t stream = nullptr);

// CUDA's C++ forms.
template <typename T> inline cudaError_t cudaMalloc(T **p, size_t size) { return cudaMalloc(reinterpret_cast<void **>(p), size); }
template <typename T> inline cudaError_t cudaHostAlloc(T **p, size_t size, unsigned int flags) {
  return cudaHostAlloc(reinterpret_cast<void **>(p), size, flags);
}
template <typename T> inline cudaError_t cudaMallocHost(T **p, size_t size, unsigned int flags = 0) {
  return cudaHostAlloc(reinterpret_cast<void **>(p), size, flags);
}
template <typename T> inline cudaError_t cudaHostGetDevicePointer(T **device, void *host, unsigned int flags) {
  return cudaHostGetDevicePointer(reinterpret_cast<void **>(device), host, flags);
}

#endif  // NFCXX_VULKAN_CUDA_RUNTIME_H
