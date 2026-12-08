- SYCL through Shokado: zero-initialized statics of an empty type (a lambda with no captures) and arrays of a class with a
  constructor (`__cxa_vec_ctor`) are lowered, as on the SPIR-V path; the device name is the Vulkan device's, and
  `max_compute_units` comes from NVIDIA's or AMD's Vulkan extension when the device has one. 50 programs of
  `tests/sycl/run.sh` pass on lavapipe.
