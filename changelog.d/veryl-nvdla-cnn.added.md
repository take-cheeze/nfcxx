- A small convolutional network for digits runs on the NVDLA-style module on the Tang Nano 20K, 0.67 ms an image with 4 kernels at a
  time (`CNN=DIR` for `tests/veryl/litex/run.sh`; `docs/notes/veryl-nvdla.md`). A layer's weights may begin at any row of the module's
  memory, so that those of a network can stay there.
