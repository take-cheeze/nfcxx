- uopgen `hmx_q4.rb` (the int4 HMX GEMM header, synced with onnxsim/tinygrad#22): the epilogue writes each output row with one
  masked HVX store instead of 16 scalar word stores, the HMX thread publishes its progress (a `barrier`) about every 8 groups
  instead of every chunk, and the codes' DMA runs as many blocks ahead as fit 480 KB. On the Q8B, 8 rows: 8x2560x20480 1.43 ->
  1.17 ms (96% of the DMA engine alone), 8x2560x4096 0.27 -> 0.235, 8x3072x2560 0.20 -> 0.17; outputs bit-identical
  (`docs/notes/uop-hmx-q4.md`).
