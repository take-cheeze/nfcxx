- `tools/npu-zenpu`: models split between the NPU and the host run RoiAlign in C, some five times as fast as onnxruntime's. Mask R-CNN
  takes 159 ms instead of 212 on an NPU 5020 with its host, its quantized file 115 instead of 157, with the same detections.
