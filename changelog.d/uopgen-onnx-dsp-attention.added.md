- `scripts/uopgen/targets/onnx_dsp.rb` computes `Softmax(q @ k * scale + mask) @ v` as one kernel (`nx_attention_*`) when the
  values are a key / value head's: each tile of 4 query rows reads its mask rows, computes only the 32-key blocks left open
  (the rest weigh exp(-87) beside 1) with an L2 prefetch of their keys and values, and falls back to every block for a row
  masked entirely. PLaMo 3's attention on the Q8B: 425 us a layer as three kernels, 112 us over a 28-token prefix of the 256
  slots, 324 us with every slot open.
