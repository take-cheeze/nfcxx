- The copies of a LiteX kernel can go on while it runs, for the runs before and after (`overlap` of `add_kernel` in `scripts/veryl_litex.py`,
  `docs/notes/veryl-fpga.md`). With it, MobileNetV2 takes 0.35 s an image on the NVDLA-style module on the Tang Nano 20K, not 0.43.
