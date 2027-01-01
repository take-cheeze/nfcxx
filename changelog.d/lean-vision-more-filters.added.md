- 52 more ffmpeg filters as ONNX (`unsharp`, `median`, `sobel`, `hue`, `colorbalance`, `pad`, `overlay`, `blend`, ...) and graphs with
  branches in `scripts/uopgen/vision/cli.rb`, with the pixels of ffmpeg. docs/notes/vision-onnx.md.
- `scripts/uopgen/vision/run.rb` runs an ffmpeg command from file to file: ffmpeg decodes and encodes, and the filters in between are a compiled
  ONNX model.
