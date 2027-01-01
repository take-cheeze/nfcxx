- `scripts/uopgen/vision/cli.rb` turns the filters of an ffmpeg command into an ONNX model, and `scripts/uopgen/vision/cv.rb` traces code
  written with OpenCV's functions into one. docs/notes/vision-onnx.md.
- `scripts/uopgen/vision/host.rb` compiles these models to native code (`scripts/uopgen/targets/host_image.rb`), 6 to 150 times faster
  than ONNX Runtime with the same pixels. docs/notes/uop-host-image.md.
