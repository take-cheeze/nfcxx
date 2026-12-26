- A layer on the NVDLA-style module (`tests/veryl/nvdla`) begins while the one before still computes or stores, where their data and their
  places in the module's memories allow it (`Chain` in `driver.h`), and the copier gets one list of runs for the whole network. On a Tang Nano
  20K ResNet-8 takes 253,562 cycles an image, not 263,201, the digit network 10,146, not 10,664, and MobileNetV2 7,461,650, not 7,487,802.
  `TIMES=1` of `tests/veryl/litex/run.sh` waits after each layer and prints its time.
