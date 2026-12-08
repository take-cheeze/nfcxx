# Hexagon V69 HMX_ACC VTCM Tile-Cache Planner (`scripts/uopgen/targets/hmx_acc.rb`)

`UopGen::HMXAcc` ports the `HMX_ACC` accumulator-resident VTCM tile-cache
planner and C helpers from `onnxsim/tinygrad` (`tinygrad/runtime/ops_dsp.py`):

- `vtcm_layout(vtcm_kb:)`: computes VTCM A/B cache base (`__HMX_AO`) and slot
  capacities (`__HMX_CA`, `__HMX_CB`) for 256 KB and multi-window VTCM sizes.
- `panel_stride(kt, vtcm_kb:)`: power-of-two / 32-tile aligned panel stride so
  no 32-tile HMX load pair crosses a 256 KB VTCM window.
- `plan_panel_cache`: checks A/B residency in VTCM tile caches.
- `emit_acc_helpers_c`: emits `__hmx_begin`, `__hmx_mac_span`, `__hmx_store`,
  `__hmx_ca`/`__hmx_cb` (both `HMX_REF` and real V69 hardware inline asm).

Test: `tests/uop/hmx/run_acc.sh`.
