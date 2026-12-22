- C++ to Veryl: several multiply-adds a cycle, with `--unroll=N` and `--lanes=ARRAY=N` (memory ports several elements wide).
  `scripts/onnx-veryl.rb --lanes=8` takes a 64 to 16 int8 layer from 1396 to 532 cycles; `docs/notes/veryl-hls.md`.
