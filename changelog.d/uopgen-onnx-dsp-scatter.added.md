- `scripts/uopgen/targets/onnx_dsp.rb` lowers `ScatterElements` (written in place when it makes a state's next value: only
  the updated elements) and `Expand`; `export_q8b.py --scatter` writes the PLaMo 3 KV caches' new rows with it from an int64
  `wslot` input (`run_q8b.py --scatter`) instead of rewriting the whole cache each pass, and the elementwise kernels unroll
  their vector loop by 4 (the MLP's SiLU * up on the Q8B 179 -> 95 us a layer).
