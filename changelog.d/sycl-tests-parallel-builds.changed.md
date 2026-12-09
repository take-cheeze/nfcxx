- `tests/sycl/run.sh` builds the programs of every section (host g++ and nfcxx, Vulkan, OpenCL, Level Zero, Shokado, WebGPU)
  in parallel (`SYCL_JOBS`, default the core count) and then runs them one by one in the listed order, as the WebGPU section
  already did; a device section builds and probes `vecadd` first and builds the rest only when the runtime is there. The CI
  leg that runs it (SYCL on WebGPU, Vulkan and Shokado), the longest of the CI matrix at about 36 min, spent nearly all of
  that compiling one program at a time.
