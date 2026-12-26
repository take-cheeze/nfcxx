- `tools/citri-nfcxx`: an engine for [citri](https://github.com/kazuho/citri) that runs the dense Qwen3 models on Vulkan with kernels
  nfcxx compiles from CUDA source: 4- and 8-bit weights quantized at the start, a key-value cache, chat and function calls. Tested
  against the numpy reference on Mesa's CPU device; not yet on a GPU.
- `NFCXX_VK_ANY_SUBGROUP=1` lets the Vulkan runtime use a device without subgroups of 32, for kernels without warp operations.
