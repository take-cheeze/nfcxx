- In a 1x1 layer whose weights and input both do not fit into the NVDLA-style module (`tests/veryl/nvdla`), groups of 8 kernels relieve one another (`Relay`
  in `driver.h`), so the weights of the next group are loaded while the others compute. MobileNetV2 on a Tang Nano 20K takes 6,902,276 cycles, not 7,078,468.
