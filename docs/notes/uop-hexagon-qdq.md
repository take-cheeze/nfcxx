# Hexagon HMX QDQ grid lowering & DSP bundler in Ruby (`scripts/uopgen/targets/hexagon_qdq.rb`)

`scripts/uopgen/targets/hexagon_qdq.rb` ports the QDQ HMX grid lowering and multi-kernel DSP graph bundler from `onnxsim/tinygrad` (`tinygrad/nn/onnx_qdq.py` and `tinygrad/runtime/support/dsp_graph.py`) to Ruby (CRuby 3.x stdlib only):

- `r64` / `need_rows`: 32-channel-blocked `(Cb, L, 32)` padded grid sizing for `Conv` (`k x k`, stride 1/2, pad `k//2`) and `MaxPool` (`3x3`, stride 2, pad 1).
- `add_consts` / `conv_requant_m`: ORT-exact fp32 `QLinearAdd` constants (`ra`, `rb`, `fixed`) and Conv requantization multiplier `M = fp32(fp32(sx * sw) / sy)`.
- `plan_qdq_grid`: validates QDQ constraints and computes per-op padded grid buffer sizes.
- `emit_graph_h`: emits `dsp_graph.py`'s `graph.h` (`G_NBUF`, `G_INPUT`, `G_OUTPUT`, `G_BLOB_BYTES`, `G_VTCM_KB`, 128-byte aligned `G_BYTES`, `G_OFF`, `g_run(B)` with `G_PROF` timing hooks).
- `emit_sim_main`: emits `dsp_graph.py`'s `SIM_MAIN` C harness for `hexagon-sim` (VTCM base from `cfgbase`, `ssr |= 1u << 26`, `blob.bin` load, and per-call `hexagon_sim_read_pcycles` profiling).
- `QFLOAT_PRELUDE` / `QFLOAT_EXP2_POLY`: Hexagon v68+ `qf32` HVX intrinsics and `2**x` Horner polynomial (`qf_ops.py`).
- `qdq_requant_ref` / `emit_qdq_requant_c`: ORT-exact fp32 `QLinearConv`/`QLinearMatMul` requantization reference and C helper (`hmxsim_rq.py`).
- `qlinear_add_ref` / `emit_qlinear_add_c` / `emit_qdq_ring_pad_c`: ORT-exact fp32 `QLinearAdd` kernel and 32-channel-blocked `(Cb, L, 32)` ring-padding helper (`onnx_qdq.py`).

## Running it

```bash
tests/uop/hexagon_qdq/run.sh   # runs ruby tests/uop/hexagon_qdq/test_qdq.rb
```

## Not covered

- `tinygrad/runtime/ops_dsp.py` HMX C intrinsic rendering (`-mhmx`, `__hmx_i8_mac`, VTCM) and `test/external/dsp/hand/` hand-written kernel headers remain in `onnxsim/tinygrad` (`dsp-consolidated`).
