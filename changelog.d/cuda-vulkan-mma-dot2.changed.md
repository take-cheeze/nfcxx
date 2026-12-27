- CUDA on Vulkan: a tensor-core product uses `VK_VALVE_shader_mixed_float_dot_product` where the driver has it (Mesa on RDNA3), which does two
  products of halves at once; `NFCXX_VK_DOT2=0` turns it off.
