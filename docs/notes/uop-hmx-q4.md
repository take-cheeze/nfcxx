# Hexagon HMX group-wise int4 GEMM (`scripts/uopgen/targets/hmx_q4.rb`)

`UopGen::HMXQ4` is the int4 weight GEMM that runs the PLaMo 3 and Qwen3 decoders on the Radxa Dragon Q8B's cDSP
(`tools/hexagon-llm`), ported from the tinygrad fork (`onnxsim/tinygrad`, branch `q8b-qwen3-hmx-q4-threads`, be988c8ef; the
kernel from branch `q4-udma`, f052e686f, onnxsim/tinygrad#21):

| Ruby | fork source | what |
|---|---|---|
| `emit_hmx_q4_h` | `test/external/dsp/hand/q4/hmx_q4.h` | the kernel, verbatim: `__hmx_q4_gemm(C, A, codes, sc, M, K, N)` |
| `emit_sim_q4_c`, `write_sim` | `test/external/dsp/hand/q4/sim_q4.c` | its hexagon-sim check against a double reference |
| `pack_int4_hmx` | `tinygrad/nn/onnx.py` `pack_int4_hmx` | the codes' tile-major layout and the scales' lanes |
| `unpack_qconst4`, `pack_from_onnx` | `nn/onnx.py` `ONNX_Q4_HMX` match | `_qconst4_grouped`'s ONNX nibbles to codes, fp32 scales to fp16 |
| `quant_g128` | `tools/hexagon-llm/qwen3/export_blocks.py` | absmax / 7 per (128-row group, column), ties to even |
| `f16_bits`, `f16_value` | numpy `astype(np.float16)` | binary16 rounding to nearest even, subnormals and overflow |
| `emit_pack_c` | `sim_q4.c`'s packing loop | the layout in C, for the parity check |

## The kernel

C (M x N, fp16) = A (M x K, fp16) @ W, with M <= 32, K a multiple of 128 up to 10240 and N a multiple of 32. The weights are
int4 codes with one fp16 scale per (group of 128 rows, column). Per 32-column block and per group, four weight tiles are expanded
from the codes into VTCM by `vlut16`, the HMX multiplies them with A's tiles, and the fp16 partial is scaled and added into a
qf32 accumulator: the scale is per group, so it cannot wait for the end of the K reduction. Built with `G_SKEL_POOL` (the graph
program's thread pool) and given at least 2816 KB of VTCM, it is threaded:

- **Chunks.** Helper threads expand chunks of up to 8 groups into a 256 KB VTCM ring, while the thread that holds the HMX lock
  multiplies them.
- **Codes by user DMA.** The user DMA engine copies each 32-column block's codes into VTCM, as many blocks ahead as fit
  480 KB (3 to 12). The HMX thread queues the copies and executes `dmpoll` while it waits, since a done bit can stay clear
  until the issuing thread runs a DMA instruction (`docs/notes/uop-hexagon-measure.md`).

Otherwise the kernel runs on one thread. `HMX_REF` builds a version with the HMX instructions stubbed out, which only has to
compile.

On the Q8B (V68), 8 rows, per call:

| GEMM | one handoff per group, `l2fetch` | chunks | chunks + DMA | + vector row stores, fewer publications |
|---|---:|---:|---:|---:|
| 8 x 2560 x 20480 | 2.15 ms | 1.54 | 1.36 (1.43 later) | 1.17 |
| 8 x 10240 x 2560 | 1.11 ms | 0.70 | 0.58 | 0.59 |
| 8 x 2560 x 4096 | | | 0.27 | 0.235 |
| 8 x 3072 x 2560 | | | 0.20 | 0.17 |

The user DMA engine alone streams the codes at 23-24 GB/s (8 x 2560 x 20480: 1.13 ms), so the K = 2560 GEMMs went from 76%
to 96% of that. On those shapes (gc = 5, 640 column blocks of 40 KB) three things cost time, found with cycle counters and
ablations:
- **The epilogue's row stores.** It wrote each output row's 64 bytes with 16 scalar word stores to L2 lines not yet present,
  which stalled the helper (0.13 ms of 1.41). One masked HVX store per row instead.
- **A barrier per chunk.** The HMX thread published each chunk with a `barrier`, which drains the HMX pipeline. It now
  publishes at each block's end and about every 8 groups (every 2 chunks of 5; fewer than the ring's slots, so a waiting
  helper always gets one): 1.28 -> 1.23 ms. Every chunk stays right for gc = 8, where publishing less often was slower.
- **DMA depth.** Three blocks in flight were only 120 KB at K = 2560. As many blocks as fit 480 KB are queued now (3 to 12).

Tried and dropped: the scales by DMA too (a 2.5 KB descriptor per block slowed the code stream, 1.28 -> 1.44 ms), `l2fetch` of
the scales 4 to 16 blocks ahead, `pause` in the spin loops, the HMX bias table loaded once instead of per group (no change),
and larger chunks (gc 10 or 20: 1.66 ms, the helpers ran out of parallel work).

The kernel was bound by neither DDR nor the HMX:
- With no work in the slices, the per-group handoffs alone took 0.90 of the 2.15 ms, about 70 ns each.
- With the weights never fetched, the kernel still took 1.69 ms.

The outputs of all versions are bit-identical, including runs that interleave the matrices.

Operand layout (`pack_int4_hmx`):
- **codes**: `(N/32, K/32, 512)` bytes. Tile `(nb, kb)` is the 32 x 32 block of codes + 8 in HMX halfword order
  (`tile_idx(i, j) = 64 (i/2) + 2 j + i%2`). Byte `j` holds halfword `128 (j/128) + (j%2 ? 64 : 0) + (j%128)/2` in its low
  nibble and that + 512 in its high nibble, the order in which `vlut16` reads them.
- **sc**: `(N/32, K/128, 64)` fp16. Lane `h` of `(nb, g)` is the scale of column `32 nb + h/2` in group `g`: one 128-byte vector
  per block and group.

## Checks (`tests/uop/hmx/run_q4.sh`)

- `pack_int4_hmx` against digests of the fork's numpy `pack_int4_hmx` on a fixed input, and against `emit_pack_c` compiled with
  the host compiler on a second shape.
- `f16_bits` round-trips all 63,488 finite fp16 values, plus ties, subnormal edges and overflow. When ported, it also matched
  numpy on 4,009 random values, as did `quant_g128`, `unpack_qconst4` and `pack_int4_hmx` on a 512 x 96 weight.
- The header compiles for Hexagon: with clang-19 in its `HMX_REF` form (the open assembler has no HMX instructions), and with
  the SDK's `hexagon-clang` (`HEXAGON_TOOLCHAIN` set) in full, threaded and not, holding `mxmem` loads.
- On the device, the same header runs in every `tools/hexagon-llm` build (PLaMo 3 at 0.100 s/token on the Q8B).

`hexagon.yml` runs every `tests/uop/hmx/run*.sh`.
