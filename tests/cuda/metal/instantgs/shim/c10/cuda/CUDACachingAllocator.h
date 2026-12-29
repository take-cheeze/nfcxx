// InstantGS on Metal: no caching allocator
#pragma once
namespace c10::cuda::CUDACachingAllocator {
inline void emptyCache() {}
}
