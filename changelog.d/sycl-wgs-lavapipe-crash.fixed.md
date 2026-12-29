SYCL on Vulkan: kernels with work-group statics (C++ AMP's `tile_static` among them) no longer read freed memory or
segfault now and then on lavapipe before Mesa 26. The emitted `Workgroup` word index is now clamped to its array.
