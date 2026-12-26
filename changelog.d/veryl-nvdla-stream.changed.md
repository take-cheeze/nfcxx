- On the NVDLA-style module (`tests/veryl/nvdla`) with 4 kernels at a time, a depthwise layer and the 1x1 layer behind it run line by line (`Stream` in `driver.h`)
  when their whole input does not fit, so what is between them never goes to the SDRAM. MobileNetV2 on a Tang Nano 20K takes 6,805,187 cycles, not 6,902,276.
