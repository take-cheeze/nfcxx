- 27 more ffmpeg filters as ONNX, 22 of them over several frames: `yadif`, `bwdif`, `w3fdif`, `kerndeint`, `tmix`, `tmedian`, `tblend`, `tlut2`,
  `atadenoise`, `dedot`, `amplify`, `telecine`, `tinterlace`, `interlace`, `weave`, `tile`, `framestep`, ... A model takes the frames around each
  one as inputs, and `scripts/uopgen/vision/run.rb` feeds them. Also `lut1d`, `pseudocolor`, `super2xsai`, `shufflepixels`, `fieldorder`.
  docs/notes/vision-onnx.md, "Filters over time".
