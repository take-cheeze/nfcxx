- 23 more ffmpeg filters as ONNX (152 of 301): the warps `rotate`, `shear`, `perspective`, `lenscorrection` and `displace`; `v360` between 12 projections; `geq`, with an
  expression for each pixel; `nlmeans`, `pp7`, `owdenoise`, `vaguedenoiser`, `bitplanenoise`; `chromakey`, `haldclut`, `colorspace`, `vignette`, `deband`, `gradfun`,
  `guided`, `noise`, `scale2ref`, `perms`, `fifo`. The generated C reads pixels at computed places, has int64 and double, and always inlines the function of a pixel.
  docs/notes/vision-onnx.md, "From an ffmpeg command".
