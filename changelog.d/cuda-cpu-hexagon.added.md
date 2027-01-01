- `NFCXX_CUDA_TARGET=cpu` and `NFCXX_CUDA_TARGET=hexagon`: `.cu` files on a processor without a GPU and on a Hexagon DSP, with
  `tools/pathb-c-emit` (Path B IR to C, a CUDA thread as a fiber) and `lib/cuda/cpu` (the Vulkan runtime's API; the DSP through the
  Hexagon worker of `tools/onnx-remote-workers`). `NFCXX_CUDA_NATIVE` runs kernels written by hand in place of compiled ones, with
  the threads of a block as lanes of vectors (`lib/cuda/cpu/native/lanes.h`, HVX on the DSP). `docs/notes/cuda-cpu.md`.
