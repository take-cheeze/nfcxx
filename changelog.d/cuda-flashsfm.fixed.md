- CUDA: FlashSfM's five `.cu` files compile. Device code has `atan2f`, `asinf`, `acosf` (in float under
  `-use_fast_math`), `tanf` and `fmodf` on GPU targets, a macro that stands only for qualifiers
  (`#define DEV __device__ __forceinline__`) keeps its functions in the device unit, a launch may choose its kernel
  (`(c ? k<4> : k<2>)<<<...>>>`), and host copies of helpers find `atomicAdd` of `double` and of 64-bit integers and
  `__shfl_xor_sync` of the other integer types.
