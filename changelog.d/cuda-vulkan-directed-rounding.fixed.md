- CUDA on Vulkan: `__fmaf_rd`, `__fadd_rd`, `__fsub_rd`, `__fadd_ru` and `__fsub_ru` rounded to the nearest on Mesa drivers (AMD), whose
  optimizer removed the test; they are now exact on every device, also for operands whose exact sum does not fit a Float64. The shuffles of
  a tensor-core product's operand B are made once, before the loop.
