- ffmpeg and OpenCV filters as ONNX graphs with the same output in every bit, proved (`lean/Vision`, `compile_correct`):
  tables, flips, crops, borders, transposition, `convolution`, `GaussianBlur`, `blur`, `filter2D`, erosion and dilation on
  8-bit planes. `scripts/uopgen/vision/define.rb` writes the model. docs/notes/vision-onnx.md has the encodings and the timings.
