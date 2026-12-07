# Measuring nfcuop's Hexagon programs (packets executed under qemu-hexagon)

Measured 2026-12-06, with clang-18 (`-mv68 -mhvx -mhvx-length=128b -O2`) and qemu-hexagon 8.2.2 from Ubuntu 24.04's `qemu-user-static`.
No Hexagon device was attached.

## What is measured

qemu-hexagon has no timing model, so this counts **packets executed**: every VLIW packet of every translation block that runs.

- **How.** `qemu-hexagon -d in_asm,exec,nochain` logs each block's packets once (`IN:`) and each execution of a block (`Trace`).
  `scripts/hexagon-qemu-profile.rb` sums them and lists the hottest blocks with their disassembly.
- **What it means.** One packet issues per cycle on an in-order VLIW core, so this is a cycle count **without stalls**: no cache
  misses, no HVX latency or resource stalls, no DMA. It measures what nfcuop and clang control (which loop nests are vectors, the
  instructions chosen, how they are packed), and nothing about memory.
- **What it is not.** It is not a prediction of time on a Snapdragon. That needs a device (`docs/notes/uop-hexagon.md`, "Not done").

`tests/uop/perf/bench_hexagon.cpp` builds each case in several variants:

- **scalar**: `scripts/uopgen --no-vector`;
- **hvx**: `render_hexagon`;
- **tile 2 / tile 4**: `scripts/uopgen --tile=2|4`, where tiling applies;
- **prefetch**: `scripts/uopgen --prefetch` (`l2fetch` one outer iteration ahead; `docs/notes/uop-kernel-script.md`). qemu has no
  cache, so this row shows only what the prefetches cost in packets;
- **dma**: `scripts/uopgen --overlap=dma` (double-buffered copies). Under qemu the copies run on the core and are counted;
- **vrmpy**: `scripts/uopgen` on an int8 matmul (`render_hexagon` keeps int8 scalar).

It runs each variant under qemu, compares the output with the interpreter bit for bit, then runs it again with logging and counts.

    NFCUOP_HEXAGON_QEMU=build/hexagon/qemu/usr/bin/qemu-hexagon-static NFCUOP_HEXAGON_CC=clang-18 bench_hexagon [quick]

(Build it like the tests: `g++ -std=c++17 -I lib/uop tests/uop/perf/bench_hexagon.cpp` plus the `lib/uop` objects, `-ldl`. A full run
takes about 12 s.)

## Results

All int32. The harness that reads the inputs and writes the outputs costs 19 packets (a one-element program), so it is negligible here.

| Case | Variant | Packets | Per unit | vs scalar |
|---|---|---:|---:|---:|
| matmul `[16,128] @ [128,256]` | scalar | 604,547 | 1.153 / MAC | 1.00× |
| | hvx | 35,550 | 0.068 / MAC | 17.0× |
| | tile 2 | 35,397 | 0.068 / MAC | 17.1× |
| | tile 4 | 39,478 | 0.075 / MAC | 15.3× |
| | prefetch | 35,647 | 0.068 / MAC | 17.0× |
| | dma | 36,003 | 0.069 / MAC | 16.8× |
| int8 matmul, same sizes (int8 `a`, `b`; int32 products and sums) | scalar | 604,547 | 1.153 / MAC | 1.00× |
| | hvx (`render_hexagon`: scalar for int8) | 602,470 | 1.149 / MAC | 1.00× |
| | vrmpy | **6,756** | 0.013 / MAC | **89.5×** |
| numpy `relu(x @ w + bias)`, same sizes | scalar | 608,907 | 1.161 / MAC | 1.00× |
| | hvx | 52,862 | 0.101 / MAC | 11.5× |
| | tile 2 | 37,982 | 0.072 / MAC | 16.0× |
| | tile 4 | 38,743 | 0.074 / MAC | 15.7× |
| | prefetch | 49,096 | 0.094 / MAC | 12.4× |
| | dma | 36,268 | 0.069 / MAC | 16.8× |
| `relu(p*q + r)`, `[64,1000]` (31 vectors and a tail of 8 per row) | scalar | 144,233 | 2.254 / element | 1.00× |
| | hvx | 17,708 | 0.277 / element | 8.1× |
| | prefetch | 18,089 | 0.283 / element | 8.0× |
| | dma | 22,636 | 0.354 / element | 6.4× |
| column sums `[128,512] -> [512]` | scalar | 56,632 | 0.864 / input element | 1.00× |
| | hvx | 2,163 | 0.033 / input element | 26.2× |
| | prefetch | 2,183 | 0.033 / input element | 25.9× |

Every variant equals the interpreter. `test_hexagon` with `NFCUOP_HEXAGON_QEMU` set also passed: all 13 of its programs, the 9 tiled
ones included, run under qemu and equal to the interpreter (6022 checks).

## What the profile shows

`scripts/hexagon-qemu-profile.rb` on the matmul (`hvx`, the same source as `scripts/uopgen --tile=1`):

- **Two blocks take 86% of the packets.** They form the reduction loop over `k`, which clang unrolled 8×: 12 + 5 = 17 packets per
  iteration, for 8 vector multiply-adds (8 × 32 int32 products).
- **The loads are not the cost.** The `B` rows are aligned `vmem` loads (no `valign` pairs here). The `A` elements are scalar `memw`
  loads splatted with `vsplat`.
- **The 32-bit multiply is the cost.** HVX has no single-instruction 32×32 multiply: each vector multiply-add is `vmpyieo` then
  `vmpyie` (accumulating), then a `vadd`. There are 16 multiply instructions in 17 packets, about 0.94 per packet, and each `vmpyie`
  depends on its `vmpyieo`.

So for an int32 matmul:

- **Vectorization works.** 17× fewer packets than scalar code, about 2.1 packets per 32 products.
- **Register tiling (`--tile`) does not help the plain matmul.** It removes loads, but loads are not the bottleneck, and at 4 rows the
  extra accumulators make clang's schedule worse (39.5k packets against 35.6k).
- **It does help the numpy layer's matmul** (52.9k → 38.0k packets with `--tile=2`). The two programs reduce the same product, but
  the numpy graph's reduction loop came out less well scheduled untiled. Why was not investigated.

The int8, dma and vrmpy rows were measured with clang-19 (vrmpy: `vrmpy(Vu.ub, Rt.b)`; with `vrmpybv` and a splat of `A` it was
9,033). The int32 rows are the same with clang-19, except tile 4 (37,619 and
36,887).

## int8 in `vrmpy`

**6,756 packets: 5.3× fewer than the same matmul in int32 HVX, 89× fewer than scalar.** The profile:

- **The reduction loop** is unrolled 8×: 8 `vrmpy` in 9 packets, 51% of the packets.
- **Each `vrmpy`** is `vrmpy(Vu.ub, Rt.b)`: one vector load of packed `B` (stored as `B + 128`) and the word of `A` as the scalar
  operand, both loaded in the packet before. There is no splat (`docs/notes/uop-kernel-script.md`, "int8 matmuls in vrmpy").
- **The rest** is the loop over the lanes (entry, exit, store) and, per row, the correction `-128 * sum_k A[i, k]` (16 `vrmpybsu` of 8
  bytes each).
- **Packing `B`** (32 KB, `vshuff`, now with a `vxor` per row) is a small part. It was the largest part while it was a byte loop (16.2k
  packets in all), and so was the `A` word while clang built it from 4 byte loads.

The steps, in packets: `vrmpybv` with a splat per `vrmpy`, 9,033; `vrmpybus` with the row sum in a scalar loop of byte extracts,
7,922; with the row sum by `vrmpybsu` per word, 7,127; per 8 bytes, 6,756.

So the gain from int8 that this note predicted is real in packets. In the reduction loops alone it is 7.5× (0.28 packets per 32
products against 2.1 for int32), near the 8× the instruction counts suggest; the whole program's 5.3× includes the loop overheads,
the packing and the correction.

## What double buffering costs under qemu

qemu cannot show the overlap: its copies run on the core, one after the other with the compute, and it has no memory timing. What it
shows is the overhead:

- **elementwise `[64,1000]`: +28%.** The copies of `p` and `q` (8 KB per row) are a large part of a kernel that does one multiply-add
  per element.
- **The int32 matmul: +1.3%** (36,003 packets against 35,550 without copies). The copies are small (16 rows of `A`, 512 bytes each,
  and the 16 rows of the reshaped result); the compute loop is the same 17 packets per 8 multiply-adds.
- **The numpy layer's matmul: 31% fewer** (36,268 against 52,862): the aligned loads and stores below give its reduction loop the
  plain matmul's schedule.

The matmul took 50,971 packets (+43%) before the copies' kernels got aligned loads and stores. The cause was not the copy: `B` is not
copied (only `A`, which is splat), and the `B` rows were read from `in_1` as before. Without copies, clang inlines `nfcuop_run` into
the harness's `main`, sees that `in_1` is the harness's 128-byte aligned `nfc_in1`, and loads the `B` rows with single `vmem`s. With
the copy loops, `nfcuop_run` is too large to inline, `in_1` is a pointer of unknown alignment, and every `B` row became two `vmem` and a
`valign` (24 packets per 8 multiply-adds instead of 17). So the 35,550 of the plain matmul depends on that inlining, which a caller
of `nfcuop_run` outside the harness does not give. With `--overlap=dma` the renderer now proves the alignment itself and says so
(`nfc_vlda` / `nfc_vsta`, `docs/notes/uop-kernel-script.md`, "Alignment"), whether or not the function is inlined.

On a device the copies would run on the DMA engine beside the compute, and the compute would read VTCM. The device side is not written
(`docs/notes/uop-kernel-script.md`, "Transfer/compute overlap").

## What prefetching costs

The prefetch rows were measured on the same day with clang-18 and clang-19, with the same counts.

- **Elementwise, column sums, plain matmul.** +0.3% to +2.2% packets: one `l2fetch` and its address per buffer per outer
  iteration, plus one per buffer before the loops. On a device, a prefetch has to save more than that in cache-miss stalls to pay off.
- **The numpy layer's matmul: 7% fewer packets** (52,862 → 49,096). The prefetch changes the loop's code, and clang schedules the
  reduction loop differently. This is the same untiled loop that `--tile=2` speeds up. It is a side effect, not the prefetch at work.
  Why was not investigated.

Whether prefetching helps needs a device. These programs' data is small (at most 256 KB per buffer), so a device run should also use
larger layers, or several layers in a row, which miss in L2.

## What follows

- **int8: done for the matmul** (above), one `vrmpy` per packet in its loop, and the quantization operators are in `hir`
  (QuantizeLinear, DequantizeLinear, MatMulInteger, QLinearMatMul), so imported models produce int8 nodes. Next: materializing a
  QuantizeLinear that feeds a matmul (the script inlines it there today); uint8; int16.
- **Overlapping transfer with compute** (`docs/notes/transfer-compute-overlap.md`) pays off once the arithmetic is that cheap and the
  data no longer fits in cache. Packet counts cannot show it; a device can.
- **Tiling should be chosen per kernel** (by a cost model or by measuring), not always on.
