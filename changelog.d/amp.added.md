- C++ AMP (`<amp.h>` in `lib/amp/include`, `scripts/sycl-build.rb --amp`, `docs/notes/amp.md`): `index`, `extent`, `array_view`,
  `array`, `parallel_for_each`, `tiled_extent`, `tiled_index`, barriers, `tile_static`, `copy`, atomics and math, run as SYCL
  kernels on the CPU or on a Vulkan device. `<amp_graphics.h>` has short vectors with swizzles and textures with samplers, and
  kernels may capture an `array` or `texture` by reference.
  Mipmaps, staging and 16-bit float textures, MSVC's scalar math functions and the device's properties in `accelerator`
  are included; Direct3D interop is not.
  `restrict(cpu|amp)` overloads, call checks and the rules of what `restrict(amp)` code may not contain are in the front end
  (`-fcppamp`), as is MSVC's `__declspec(property)`. `tests/amp/run.sh`.
