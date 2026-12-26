- ffmpeg and OpenCV filters as custom ONNX operators (`nfcxx.ffmpeg`, `nfcxx.opencv`): each node carries its proved
  definition as a function of standard operators (`scripts/vision_onnx.py --custom`, `--define`, `--lower`), and
  `tools/vision-ops` has OpenCV kernels for ONNX Runtime. docs/notes/vision-onnx.md, "Custom operators".
