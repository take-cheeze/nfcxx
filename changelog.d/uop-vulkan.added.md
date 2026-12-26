- nfcuop's CUDA back end and graphs run on Vulkan devices with `NFCXX_CUDA_TARGET=vulkan`. The Vulkan target honours
  `NFCXX_CUDA_FMAD=0` and has Float64 `sqrt`, `cudaPointerGetAttributes` and `nfcxx_vk_kernel_name`.
