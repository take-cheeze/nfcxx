// InstantGS on Metal (docs/notes/cuda-metal.md): the memory of nfcxx's Metal runtime as a PyTorch device, PrivateUse1. A
// tensor's data_ptr() is the device address that kernels take. Tensors are made, viewed and copied here; every other
// operator runs on the CPU with copies of its arguments (PyTorch's cpu_fallback), which is for the few a program does
// outside its kernels.
#include <ATen/ATen.h>
#include <ATen/EmptyTensor.h>
#include <ATen/NativeFunctions.h>
#include <ATen/native/CPUFallback.h>
#include <c10/core/Allocator.h>
#include <c10/core/impl/DeviceGuardImplInterface.h>
#include <cuda_runtime.h>
#include <torch/library.h>

namespace {

void check(cudaError_t status, const char* what) { TORCH_CHECK(status == cudaSuccess, what, ": ", cudaGetErrorString(status)); }

void release(void* p) {
  if (p != nullptr) cudaFree(p);
}

struct Allocator final : c10::Allocator {
  at::DataPtr allocate(size_t n) override {
    void* p = nullptr;
    if (n != 0) check(cudaMalloc(&p, n), "device memory");
    return {p, p, &release, at::Device(at::kPrivateUse1, 0)};
  }
  at::DeleterFnPtr raw_deleter() const override { return &release; }
  void copy_data(void* dest, const void* src, std::size_t count) const override {
    check(cudaMemcpy(dest, src, count, cudaMemcpyDeviceToDevice), "device copy");
  }
};
Allocator g_allocator;
REGISTER_ALLOCATOR(at::kPrivateUse1, &g_allocator);
// one device and no streams: nothing to switch
C10_REGISTER_GUARD_IMPL(PrivateUse1, c10::impl::NoOpDeviceGuardImpl<c10::DeviceType::PrivateUse1>);

const c10::DispatchKeySet kKeys(c10::DispatchKey::PrivateUse1);

at::Tensor empty(at::IntArrayRef size, std::optional<at::ScalarType> dtype, std::optional<at::Layout>,
                 std::optional<at::Device>, std::optional<bool>, std::optional<at::MemoryFormat> format) {
  return at::detail::empty_generic(size, &g_allocator, kKeys, c10::dtype_or_default(dtype), format);
}

at::Tensor empty_strided(at::IntArrayRef size, at::IntArrayRef stride, std::optional<at::ScalarType> dtype,
                         std::optional<at::Layout>, std::optional<at::Device>, std::optional<bool>) {
  return at::detail::empty_strided_generic(size, stride, &g_allocator, kKeys, c10::dtype_or_default(dtype));
}

bool on_device(const at::Tensor& t) { return t.device().type() == at::kPrivateUse1; }

// A tensor of the CPU with the sizes, strides and contents of t (of the device): its whole storage is read.
at::Tensor mirror(const at::Tensor& t) {
  const size_t bytes = t.storage().nbytes();
  at::Tensor flat = at::empty({static_cast<int64_t>(bytes)}, at::TensorOptions().dtype(at::kByte));
  if (bytes != 0) check(cudaMemcpy(flat.data_ptr(), t.storage().data(), bytes, cudaMemcpyDeviceToHost), "copy to the host");
  at::Tensor out = at::empty({0}, at::TensorOptions().dtype(t.dtype()));
  out.set_(flat.storage(), t.storage_offset(), t.sizes(), t.strides());
  return out;
}

bool plain(const at::Tensor& a, const at::Tensor& b) {
  return a.dtype() == b.dtype() && a.is_contiguous() && b.is_contiguous() && a.sizes() == b.sizes() && !a.is_conj() &&
         !b.is_conj() && !a.is_neg() && !b.is_neg();
}

// dst = self, where one of them at least is of the device
at::Tensor copy_from(const at::Tensor& self, const at::Tensor& dst, bool) {
  if (plain(self, dst)) {
    if (self.nbytes() != 0) {
      const cudaMemcpyKind kind = !on_device(self) ? cudaMemcpyHostToDevice : !on_device(dst) ? cudaMemcpyDeviceToHost : cudaMemcpyDeviceToDevice;
      check(cudaMemcpy(dst.data_ptr(), self.data_ptr(), self.nbytes(), kind), "tensor copy");
    }
    return dst;
  }
  const at::Tensor from = on_device(self) ? mirror(self) : self;
  if (!on_device(dst)) {
    const_cast<at::Tensor&>(dst).copy_(from);
    return dst;
  }
  at::Tensor to = mirror(dst);
  to.copy_(from);
  const size_t bytes = dst.storage().nbytes();
  if (bytes != 0) check(cudaMemcpy(dst.storage().mutable_data(), to.storage().data(), bytes, cudaMemcpyHostToDevice), "copy to the device");
  return dst;
}

at::Tensor copy_from_and_resize(const at::Tensor& self, const at::Tensor& dst) {
  if (dst.numel() == 0 && self.numel() != 0) const_cast<at::Tensor&>(dst).resize_(self.sizes());
  return copy_from(self, dst, false);
}

// resize_ of a device tensor: more memory is a new buffer with the old contents
const at::Tensor& resize(const at::Tensor& self, at::IntArrayRef size, std::optional<at::MemoryFormat>) {
  at::TensorImpl* const impl = self.unsafeGetTensorImpl();
  impl->set_sizes_contiguous(size);
  const size_t need = (impl->storage_offset() + impl->numel()) * self.dtype().itemsize();
  const at::Storage& storage = self.storage();
  if (need > storage.nbytes()) {
    TORCH_CHECK(storage.resizable(), "resize_: the storage of this tensor is not resizable");
    at::DataPtr next = g_allocator.allocate(need);
    if (storage.nbytes() != 0) g_allocator.copy_data(next.get(), storage.data(), storage.nbytes());
    storage.set_data_ptr_noswap(std::move(next));
    storage.set_nbytes(need);
  }
  return self;
}

at::Tensor& set_storage(at::Tensor& self, at::Storage source, int64_t offset, at::IntArrayRef size, at::IntArrayRef stride) {
  at::TensorImpl* const impl = self.unsafeGetTensorImpl();
  impl->set_storage_keep_dtype(std::move(source));
  impl->set_storage_offset(offset);
  if (stride.data() != nullptr) impl->set_sizes_and_strides(size, stride);
  else impl->set_sizes_contiguous(size);
  return self;
}

at::Tensor& set_tensor(at::Tensor& self, const at::Tensor& source) {
  return set_storage(self, source.storage(), source.storage_offset(), source.sizes(), source.strides());
}

// A convolution of device tensors is this operator, which the fallback does not take: on the CPU, with copies.
at::Tensor convolution(const at::Tensor& input, const at::Tensor& weight, const std::optional<at::Tensor>& bias, at::IntArrayRef stride,
                       at::IntArrayRef padding, at::IntArrayRef dilation, bool transposed, at::IntArrayRef output_padding, int64_t groups) {
  const std::optional<at::Tensor> cpu_bias = bias && bias->defined() ? std::optional<at::Tensor>(bias->cpu()) : std::nullopt;
  return at::convolution(input.cpu(), weight.cpu(), cpu_bias, stride, padding, dilation, transposed, output_padding, groups).to(input.device());
}

void fallback(const c10::OperatorHandle& op, torch::jit::Stack* stack) { at::native::cpu_fallback(op, stack); }

TORCH_LIBRARY_IMPL(aten, PrivateUse1, m) {
  m.impl("empty.memory_format", TORCH_FN(empty));
  m.impl("empty_strided", TORCH_FN(empty_strided));
  m.impl("_copy_from", TORCH_FN(copy_from));
  m.impl("_copy_from_and_resize", TORCH_FN(copy_from_and_resize));
  m.impl("resize_", TORCH_FN(resize));
  m.impl("set_.source_Storage_storage_offset", TORCH_FN(set_storage));
  m.impl("set_.source_Tensor", TORCH_FN(set_tensor));
  m.impl("convolution_overrideable", TORCH_FN(convolution));
  // views share the memory: PyTorch's own, which touch no data
  m.impl("view", TORCH_FN(at::native::view));
  m.impl("as_strided", TORCH_FN(at::native::as_strided_tensorimpl));
  m.impl("_reshape_alias", TORCH_FN(at::native::_reshape_alias));
  m.impl("unfold", TORCH_FN(at::native::unfold));
}

TORCH_LIBRARY_IMPL(_, PrivateUse1, m) { m.fallback(torch::CppFunction::makeFromBoxedFunction<&fallback>()); }

}  // namespace
