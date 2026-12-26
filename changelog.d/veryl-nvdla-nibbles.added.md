- The copier of `scripts/veryl_litex.py` can load numbers of 4 bits as bytes, two words of the kernel's memory a cycle (`add_kernel(..., nibbles="Q")`). `scripts/onnx-nvdla.rb`
  stores the weights of a layer so if all are from -8 to 7, and `narrow_last()` in `tests/veryl/nvdla/quantize.py` makes those of a network's last layer so. MobileNetV2 on
  a Tang Nano 20K takes 6,640,037 cycles, not 6,805,187, with as many of 2825 images right.
