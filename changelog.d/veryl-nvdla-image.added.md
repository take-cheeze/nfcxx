- The NVDLA-style module does depthwise convolutions and pooling of the maximum and the average, and takes images of 1 to 4 channels as plain
  bytes: the copier makes the rows of its memory from them (`window` of `add_kernel`). The digit network takes 0.41 ms an image on the
  Tang Nano 20K, not 0.67 (`docs/notes/veryl-nvdla.md`).
