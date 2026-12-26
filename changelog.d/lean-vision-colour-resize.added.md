- Colour conversion and resizing in ONNX with the pixels of ffmpeg's `scale` and `format` (8-bit gray, planar YUV, gbrp, rgb24
  and bgr24, ten algorithms) and of OpenCV's `cvtColor`, `inRange` and `resize`, as custom operators, as `ai.onnx` operators, and
  as native code. `scripts/vision_ffmpeg.py` takes `-s`, `-pix_fmt` and `-sws_flags` after the input, and `scripts/vision_cv.py`
  images of three channels. docs/notes/vision-onnx.md, "Colours and sizes".
