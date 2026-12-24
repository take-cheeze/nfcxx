- MobileNetV2 for ImageNet (224x224, quantized by onnxsim) runs on the NVDLA-style module on the Tang Nano 20K, 0.46 s an image.
  `scripts/onnx-nvdla.rb` rounds layers with very different scales better, gives the layers' outputs shared memory and takes a `Reshape` to a
  computed shape (`docs/notes/veryl-nvdla.md`).
