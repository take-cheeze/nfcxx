- The NVDLA-style module's driver copies a layer's input once if all its weights fit, and writes only the registers that change between runs:
  MobileNetV2 takes 0.43 s an image on the Tang Nano 20K, 6 % less.
