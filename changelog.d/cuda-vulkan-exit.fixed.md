- CUDA on Vulkan: a program could crash when it ended on NVIDIA's driver, which still compiled a kernel in a thread of its own. The
  runtime now ends the device first. A call from a destructor that runs after that is refused with `cudaErrorNoDevice`.
