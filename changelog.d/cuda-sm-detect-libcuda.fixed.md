- CUDA: when `nvidia-smi` cannot answer (NVML and the kernel module differ in version after a driver update), the GPU's
  compute capability comes from the CUDA driver instead of silently falling back to sm_75, whose images newer GPUs
  cannot load; a GPU that neither answers for gets a warning.
