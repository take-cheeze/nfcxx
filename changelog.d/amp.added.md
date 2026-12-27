- C++ AMP (`<amp.h>` in `lib/amp/include`, `scripts/sycl-build.rb --amp`, `docs/notes/amp.md`): `index`, `extent`, `array_view`,
  `array`, `parallel_for_each`, `tiled_extent`, `tiled_index`, barriers, `tile_static`, `copy`, atomics and math, run as SYCL
  kernels on the CPU or on a Vulkan device. No textures or `restrict` checking yet. `tests/amp/run.sh`.
