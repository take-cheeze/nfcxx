# Hexagon V69 HMX Block & Kernel Helpers (`scripts/uopgen/targets/hmx_kernels.rb`)

`UopGen::HMXKernels` ports the V69 HMX block-op header (`hmx_block.h`), FastRPC
runtime header (`hmx_runtime.h`), and `:cm` int8 GEMM weight packer & VTCM
layout planner (`hmx_gemm_u8.h`) from `onnxsim/tinygrad`
(`test/external/dsp/hand/hmx/`):

- `emit_hmx_block_h`: `hmx_blk_mac_f16`, `hmx_blk_mac_u8s8`, `hmx_blk_mac_u8cm`,
  `hmx_blk_mac_u8cm_deep`, and `:after` store intrinsics.
- `emit_hmx_runtime_h`: `hmx_rt_power` (`HAP_power_set_HMX`), `hmx_rt_acquire`,
  `hmx_rt_lock`/`unlock`, `hmx_rt_release`.
- `pack_w_u8cm` & `gemm_u8_vtcm_layout`: Ruby reference + `emit_gemm_u8_helpers_c`
  C parity helpers with 256 KB VTCM activation-window validation.

Test: `tests/uop/hmx/run_kernels.sh`.
