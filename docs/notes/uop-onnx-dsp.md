# ONNX to a Hexagon graph program in nfcxx (`scripts/uopgen/targets/onnx_dsp.rb`)

`tools/hexagon-llm` builds its cDSP programs with the tinygrad fork (`onnxsim/tinygrad`). The fork matches ONNX patterns
in its importer (`nn/onnx.py`), schedules and renders the kernels, and emits the program. The work is being split between
the two repositories that should own it:

- **onnxsim** rewrites the patterns into explicit ops. For example, an int4 `DequantizeLinear` + `MatMul` becomes
  `com.microsoft::MatMulNBits` (`onnxsim.fuse_dequantize_matmul_nbits`, onnxsim/onnxsim#2395). The codes are repacked, not
  re-quantized.
- **nfcxx** generates the code from those ops. `UopGen::OnnxDSP` reads the model (`onnx_model.rb`, a ModelProto reader in
  Ruby) and builds the kernel calls as a `DSPGraph::Capture`. `dsp_graph.rb` then emits, builds and packs the program
  (`docs/notes/uop-dsp-graph.md`).

```
onnxsim.fuse_dequantize_matmul_nbits(model)                                     # Python, onnxsim
tools/hexagon-llm/common/compile_nfcxx.rb model.onnx model.tghx [manifest.json]   # HEXAGON_SDK_ROOT, HEXAGON_TOOLCHAIN
```

`compile_nfcxx.rb` takes the same arguments as `compile_v69.sh`, so `onnx-remote-compiler --command` can call either one.

## What it supports so far

- **Graph inputs and outputs:** float32, static shapes. The last dimension is the row.
- **`com.microsoft::MatMulNBits`:** `bits` 4, `block_size` 128, no zero points (or all of them 8), `K % 128 == 0`,
  `N % 32 == 0`, at most 32 rows.
  - It runs as the HMX int4 GEMM (`hmx_q4.rb`).
  - `pack_matmul_nbits` repacks the weight straight from `MatMulNBits`' bytes into the kernel's tile-major codes and fp16
    scale lanes. The result is `pack_int4_hmx`'s layout, computed a 32-column block at a time from byte strings. A
    2560 x 20480 weight takes about 20 s in Ruby.
- **Values between ops** stay fp16 on the device, as in the fork's `GEMM_FP16`. HVX conversions sit at the graph's inputs
  and outputs. A conversion runs on the thread pool when each of the 4, 3 or 2 threads gets at least 16K elements and the
  threads divide its rows; this is the fork's `apply_threads` with its v68+ `thread_min_elems`.

Any other op stops the compile with the op's name.

## Checked against the fork

The kernels and their sources are written the way the fork's renderer writes them for these ops. For the same model, nfcxx
gives the same capture as the fork's `examples/dsp_graph_onnx.py` with `ONNX_Q4_HMX=1 GEMM_FP16=1 HMX=1 HMX_VTCM_KB=3072`:
the same calls, kernel sources, arguments, thread counts, weight bytes and program lines. nfcxx reads the `MatMulNBits`
form and the fork reads its own pattern.

The one difference is between two chained GEMMs. The fork's fp32 round trip of the product becomes an fp16 copy kernel,
while nfcxx passes the product on directly.

- **`tests/uop/hexagon_graph/test_onnx_dsp.rb`** (122 checks) covers four models. Its fixture,
  `fixtures/onnx_dsp.json.gz`, is made by `mk_onnx_fixture.py` with the fork and onnxsim:
  - 8 x 256 x 512;
  - 8 x 10240 x 64, whose input conversion is threaded;
  - a [1, 4, 256] input;
  - a chain of two GEMMs, with the fork's copy taken out before comparing.

  The test also checks the repack against `hmx_q4.rb`'s `pack_int4_hmx`, the reader, and the refusals.
- **On the Q8B (2026-12-09):** for 8 x 256 x 512, 8 x 2560 x 2560, 8 x 10240 x 2560 and 8 x 2560 x 20480, the emitted
  `graph.h`, `k<n>.c`, `blob.bin` and the kernel objects are identical to the fork's. The 8 x 256 x 512 artifact is identical
  byte for byte. For the others, only the linked `tg_graph.so` differs: `hexagon-link` doesn't reproduce its own output
  (relinking the same objects twice gives different bytes). On the board both programs give bit-identical outputs. Their
  kernel times are the same within noise: 1.42 and 1.43 ms for 8 x 2560 x 20480, 0.61 ms for 8 x 10240 x 2560.

## Next

- Have the exporters (`plamo3/export_q8b.py`, `qwen3/export_blocks.py`) write standard int4 `DequantizeLinear` in place of
  `plamo3_onnx._qconst4_grouped`'s unpacking arithmetic. onnxsim then fuses it.
- Cover the rest of a decoder layer with nfcxx's own kernels: RMS norm, RoPE, the split attention with its KV caches,
  softmax, SwiGLU and the argmax. That code is still the fork's (`ops_dsp.py`, `heuristic.py`).
- Move the QDQ CNN path the same way (`QLinearConv` and a table-lookup op from onnxsim, `hmx_qconv.rb` in nfcxx).
