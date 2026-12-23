- C++ to Veryl: a loop nest becomes one pipeline (loop flattening), and the generator reports a floor for the cycles of a
  run. On the Tang Nano 20K an 8x8 `matmul` takes 518 cycles (floor 512, before 914) and a 64 to 16 int8 ONNX layer with 8
  products a cycle 144 (floor 128, before 532); `docs/notes/veryl-hls.md`.
