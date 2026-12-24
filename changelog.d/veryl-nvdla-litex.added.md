- The NVDLA-style convolution runs in the LiteX SoC of the Tang Nano 20K with 2 or 4 kernels at a time, up to 29.4 products a cycle
  from the SDRAM and back (`CONV=4` for `tests/veryl/litex/run.sh`). A driver splits layers that are larger than its memories, and the
  kernels' copies can be of several blocks a fixed distance apart (`strided` of `add_kernel`); `docs/notes/veryl-nvdla.md`.
