- SYCL through Shokado (`scripts/sycl-build.rb --backend=shokado`, `docs/notes/sycl-shokado.md`): kernels are lowered to Bento,
  the shading language of Shokado (`3rd/shokado`, built by `scripts/setup-shokado.sh`), by `scripts/pathb-bento-emit.rb`, and
  Shokado compiles them to SPIR-V (DXIL, AIR and GLSL on request, compile-only); `lib/sycl/include/sycl/rt_shokado.hpp` runs
  them on a Vulkan device, compiling per work-group size. 64-bit integers are real; `double` is refused. 34 programs of
  `tests/sycl/run.sh` pass on lavapipe.
