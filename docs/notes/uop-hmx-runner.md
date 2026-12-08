# Hexagon V69 HMX Static Graph Runner Planner (`scripts/uopgen/targets/hmx_runner.rb`)

`UopGen::HMXRunner` ports the host-side graph runner planner and shared C
header from `onnxsim/tinygrad` (`test/external/dsp/hand/hmx/runner/`):

- `plan_sources(k, s)`: builds stride-1/2 phase and column-shift sources and tap
  offset tables (`rn_sources`).
- `VTCMAllocator`: 2048-byte aligned first-fit allocator over op liveness
  intervals (`rn_alloc`).
- `plan_graph`: union-find flat-geometry unification across `add` and stride-1
  `conv` ops, DDR-resident input detection, and VTCM layout planning.
- `emit_rn_model_h`: shared host/DSP `rn_model_t` C struct header.

Test: `tests/uop/hmx/run_runner.sh`.
