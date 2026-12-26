- The NVDLA-style module with 4 kernels at a time (`docs/notes/veryl-nvdla.md`) takes a row of a depthwise kernel of 3x3 a step, not one of
  its 9 weights (`slide`): it goes along the columns of the input and keeps the two columns before in registers, so that 24 of the 64
  multipliers are at work and not 8. A row of the weights of such a layer has each kernel's three in the first bytes of its 8, and of any other
  depthwise layer with 8 kernels a step its one. MobileNetV2 on a Tang Nano 20K: 8.25 million cycles an image, not 9.17, 138 ms at 60 MHz.
