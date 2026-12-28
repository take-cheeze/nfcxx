- SYCL on Vulkan: `work_group_static` and `thread_local` variables in a kernel are now one object per work-group, atomics
  included. Before, each work-item read its own memory and got wrong values.
