// InstantGS on Metal: there is one device, so the guard does nothing
#pragma once
#include <c10/core/Device.h>
namespace c10::cuda {
struct CUDAGuard {
  explicit CUDAGuard(int) {}
  explicit CUDAGuard(c10::Device) {}
};
}
