// sycl::ext::oneapi::experimental::work_group_static (sycl_ext_oneapi_work_group_static): work-group local storage declared
// in a kernel. The class here only gives the type: the SPIR-V emitters (wgs_layout) see a local object of this type and put
// it in the work-group's Workgroup memory, on Vulkan and OpenCL. On the host it is an ordinary object of the running
// work-item, so kernels that share through it do not work there.
#ifndef NFCXX_SYCL_EXT_ONEAPI_WORK_GROUP_STATIC_HPP
#define NFCXX_SYCL_EXT_ONEAPI_WORK_GROUP_STATIC_HPP

#include <sycl/sycl.hpp>

namespace sycl {
namespace ext::oneapi::experimental {

template <class T> class work_group_static {
 public:
  work_group_static() = default;
  T &get() { return *reinterpret_cast<T *>(storage_); }
  const T &get() const { return *reinterpret_cast<const T *>(storage_); }
  operator T &() { return get(); }
  operator const T &() const { return get(); }

 private:
  alignas(16) unsigned char storage_[sizeof(T)];
};

}  // namespace ext::oneapi::experimental
}  // namespace sycl

#endif
