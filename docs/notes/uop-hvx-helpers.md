# HVX kernel helpers (`scripts/uopgen/targets/hvx_helpers.rb`)

`UopGen::HVXHelpers` holds the C that the tinygrad fork's DSP renderer puts in front of a generated Hexagon kernel, ported from
`tinygrad/runtime/ops_dsp.py` (`onnxsim/tinygrad`, branch `q8b-qwen3-hmx-q4-threads`, be988c8ef) at its v68+ defaults
(`HVX_QFLOAT`, `HVX_QF_MATH`, `HVX_QF_BAR_VOR`, `HVX_HF_EXP2=1`). Deciding which UOps get which helper stays in the fork. Here,
each helper is a function of what a kernel uses.

| Ruby | fork | what |
|---|---|---|
| `qf_helpers(widths)` | `_qf_helpers` | qf32 multiplies forced through IEEE sf (`__hvx_mul_f<n>`) |
| `qf_bar`, `qf_mulsf` | `_qf_bar`, `_qf_mulsf` | the sf barrier: `vor x, x` (`bar_vor: false`, the older empty asm) |
| `qf_math_helpers(uses)` | `_qf_math_helpers` | exp2 / reciprocal / sqrt / log2 in qf32 vectors and scalars, `__TG_<OP>` `_Generic`s |
| `hf_exp2_helpers(widths, qf16:)` | `_hf_exp2_helpers` | half exp2 over 64-lane registers, in qf16 or hf |
| `cmp_helpers(mask, float)` | `_cmp_helpers` | mask lanes, exact vector trunc and float -> int |
| `hvx_chunked(n, args) { }` | `_hvx_chunked` | an op per 32-lane register of an n-lane vector, odd widths padded |
| `transpose_helper(t, n)` | `_transpose_helper` | the n x n butterfly transpose (`HVX_TRANSPOSE_NET`) |
| `gather_helper(n, rel, name, t, span)` | `_gather_helper` | a strided gather as whole-vector loads and a shuffle tree |
| `hmx_wmma_helper`, `hmx_i8_wmma_helper`, `vrmpy_helper` | `_hmx_wmma_helper`, `_hmx_i8_wmma_helper`, render_kernel | the tensor-core tile ops |
| `hmx_acc_helpers(vtcm_kb:)` | `_HMX_ACC_HELPERS` | `HMX_ACC`: the accumulator kept in the HMX, tile packing and caches, slots sized for the VTCM grant |
| `H2F`, `QACC`, `SF_BARRIER`, `L2BOX`, `HMX_QADD_HELPERS`, `DW_HVX_HELPERS`, `MSDA_CALL`, `ROWCOPY`, `SOFTMAX_H16`, `SOFTMAX_GRP`, `HF_EXP2(_QF16)`, `QF_LOG2_V/S`, `TRUNCF`, `FCMP` | the same names with `_` | fixed helpers, verbatim |
| `ATTN_SOFTMAX_H`, `HMX_ATTN_H` | `test/external/dsp/hand/attn/` | the hand-written attention kernels, verbatim |
| `prelude(features)` | `DSPRenderer.render_kernel` | the helpers in the renderer's order, `__hvx_mulsf` once, the hand kernels for the custom calls used, and the `/* vtcm-gathered */`, `/* hmx-tile */`, `/* vtcm-resident */` comments the graph emitter reads (`docs/notes/uop-dsp-graph.md`) |

`prelude` takes the MSDA and int4 GEMM headers as arguments (`msda_kernel_h`, `q4_h`), from their own ports
(`hexagon_attention.rb`, `hmx_q4.rb`).

## Checks (`tests/uop/hvx_helpers/run.sh`)

- **Grid:** each emitter over a grid of inputs must equal the fork's output for the same inputs (`expected.json.gz`). The inputs
  cover:
  - widths 16 to 256, odd widths, scalar forms, both barriers and both hf exp2 forms;
  - transposes of four types, gathers of five strides;
  - the HMX accumulator at 256, 1024 and 3072 KB.

  `mk_expected.py` makes it with the fork: the emitters that take a kernel's UOps get stand-ins, and the predicates that classify
  a UOp are replaced by ones reading the stand-ins. The fixed helpers must have the fork's sha256.
- **Real kernels:** ten kernels the fork generated for one PLaMo 3 layer on the Q8B (`kernels.json.gz`). For each, the test reads
  the helpers the kernel defines and requires `prelude`'s output for them to appear in the kernel verbatim. Between them, the
  kernels use:
  - qf32 multiplies, exp2 / reciprocal / sqrt, hf exp2;
  - the transpose network, the scalar half conversion, l2fetch boxes;
  - row copies and the HMX accumulator.
- **Compile:** a prelude with most helpers compiles for Hexagon v68 with qfloat HVX (`clang-19 -mhvx-qfloat`).

The fork itself fails on a 96-lane `hvx_chunked` (three registers don't pair up), so the renderer never produces that width and
the grid leaves it out.
