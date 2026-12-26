- `visionfilter`, a GStreamer element that runs the filters of an ffmpeg command as compiled code (`tools/vision-gst`), on libraries
  that `scripts/vision_ffmpeg.py -o kernel.so` writes. docs/notes/vision-onnx.md, "In GStreamer".
- 16 more ffmpeg filters as ONNX: `removegrain`, `cas`, `colortemperature`, `colorize`, `huesaturation`, `selectivecolor`, `chromahold`,
  `xmedian`, `mix`, `limitdiff`, `maskedclamp`, `premultiply`, `unpremultiply`, `framepack`, `scroll`, `swaprect`.
