- `scripts/uopgen/targets/hmx_q4.rb`: the int4 HMX GEMM kernel follows the tinygrad fork's onnxsim/tinygrad#21. Its threads
  now hand off chunks of up to 8 groups instead of one group at a time, and the user DMA engine copies the int4 codes into
  VTCM. On the Q8B, a 8 x 2560 x 20480 GEMM goes from 2.15 to 1.36 ms with bit-identical outputs, and PLaMo 3 decode from
  0.153 to 0.116 s/token (`tools/hexagon-llm/plamo3`).
