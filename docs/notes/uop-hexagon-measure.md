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

## On a device: a V68 cDSP

The programs above, and the overlap variants, were run on a Hexagon **V68** compute DSP: a Radxa Dragon Q8B (SC8280XP) under
Linux, in an unsigned protection domain through FastRPC. Each program was rendered from `bench_hexagon.cpp`'s cases with
`render_script`, built with hexagon-clang 19.0.04 (`-mcpu=hexagonv68 -mhvx -mhvx-length=128b -O2`) into its own FastRPC skel, and
called as `nfcuop_run` on a QuRT thread that holds the HVX lock. Buffers are 128-byte aligned. Each case also has a version 8× larger
(K×8 for the matmuls, rows×8 for the elementwise case) whose data does not fit in L2. The harness (an IDL, the skel, a board client)
is not in the repository.

**Correctness, all 30 programs.** Each output equals `evaluate_array` bit for bit. The runs alternate two input sets (A B A B), and
every repeat equals the first run of its set, so no copy was stale. Every variant's B output equals the plain `hvx` build's.
`dmstart`, `dmlink` to an idle or a busy engine, `dmwait` and the `release(d):at` fence work as `--dma=udma` emits them. Copies between
cached DDR buffers, with no bypass bits and no cache maintenance, were always right.

**Time** (µs, fastest of 200 runs, the better of two rounds, one hardware thread, no clock vote). `vtcm` is the `udma` program with
its `nfc_dma<k>` buffers in VTCM (acquired through `HAP_compute_res`) instead of static arrays, edited by hand:

| case | hvx | shim | udma | vtcm | prefetch |
|---|---:|---:|---:|---:|---:|
| matmul [16,128]@[128,256] | 116 | 104 | 106 | 623 | 116 |
| numpy relu(x@w+bias), same size | 116 | 105 | 107 | 623 | 117 |
| relu(p*q+r) [64,1000] | 36 | 71 | 52 | 48 | 36 |
| matmul, K×8 | 1887 | 1729 | **1390** | 5002 | 1969 |
| numpy layer, K×8 | 1750 | 1552 | **1399** | 4973 | 1987 |
| relu(p*q+r), rows×8 [512,1000] | 2584 | 1428 | 739 | 682 | **508** |

Times move between sessions with the clocks: a run a day earlier gave 94 / 91 / 998 µs for the small matmul's `hvx` / `udma` and the
K×8 matmul's `udma`, and 276 µs for the large elementwise case's `prefetch`. The maxima reach 2 to 3× the minima on the large cases,
so compare minima, and compare columns of one run.

- **Small data** (fits in L2): the user DMA does not pay; descriptor setup and a `dmwait` per outer iteration cost more than they
  hide.
- **Matmuls that miss in L2:** `--dma=udma` is the fastest, 20 to 26% under plain HVX.
- **Streaming elementwise:** `--prefetch` is the fastest, then the user DMA. Under qemu prefetching was only overhead (above).
- **VTCM as the copy's destination is 5× slower for the matmuls** and 8% faster than DDR for the elementwise case. In the matmul
  the copied buffer is the row of `A`, which the loop reads by scalar loads (`nfc_vsplat(nfc_cur0[k])`): 16,384 of them cost
  (623 − 106) µs, about 30 ns each; the K×8 case gives 27 ns. Scalar loads from VTCM are that slow; vector loads from it are not. So a
  copy may go to VTCM only when every read of it is a vector load, and the copy that pays in VTCM is the vector operand (`B`'s
  tile), which `--overlap=dma` does not copy today.

**`--vtcm`: `B` staged in VTCM.** The copy of `B` that pays is the whole of it, once per kernel, since every row reads it. With
`--vtcm` (`docs/notes/uop-kernel-script.md`, "Operands staged in VTCM") the generated programs, copy included, on the same day:

| case | hvx | udma | prefetch | `--dma=udma --vtcm` | `--overlap=dma --vtcm` |
|---|---:|---:|---:|---:|---:|
| matmul [16,128]@[128,256] (B 128 KB: not staged) | 116 | 107 | 116 | 107 | 104 |
| matmul, K×8 (B 1 MB) | 1938 | 1440 | 2105 | **628** | 891 |
| numpy layer, K×8 (w 1 MB) | 1883 | 1388 | 2046 | **628** | 882 |
| relu(p*q+r), rows×8 (r 4 KB: not staged) | 2567 | 772 | **429** | 713 | 1441 |

The K×8 matmul is 3.1× faster than plain HVX and 2.3× faster than `--dma=udma` alone. With the copy shim (a vector `memcpy` into
VTCM) instead of the engine it is still 2.2× faster than plain. Staging a hand-edited program's 128 KB `B` cost 2 µs and gained
nothing, which is where the default minimum of 256 KB comes from. Every output equals the interpreter's.

**`--auto`: chosen per kernel** (`docs/notes/uop-kernel-script.md`, "Per kernel"): the copies and staging for the matmul kernels,
`l2fetch` for the elementwise ones. Rendered with `--auto --dma=udma`, run twice on a later day, fastest of each round (µs):

| case | hvx | udma | prefetch | `--dma=udma --vtcm` | `--auto --dma=udma` |
|---|---:|---:|---:|---:|---:|
| matmul [16,128]@[128,256] | 116 / 116 | 106 / 106 | 116 / 116 | 107 / 107 | 105 / 105 |
| numpy relu(x@w+bias), same size | 116 / 116 | 107 / 107 | 117 / 117 | 107 / 107 | 105 / 105 |
| relu(p*q+r) [64,1000] | 39 / 36 | 59 / 58 | 36 / 36 | 59 / 58 | 36 / 37 |
| matmul, K×8 | 1974 / 1985 | 1525 / 1382 | 2045 / 2141 | 629 / 629 | 627 / 627 |
| numpy layer, K×8 | 1806 / 1954 | 1516 / 1422 | 1960 / 1947 | 630 / 630 | 629 / 628 |
| relu(p*q+r), rows×8 | 2766 / 2502 | 697 / 781 | 512 / 428 | 779 / 712 | 442 / 511 |

In every case `--auto` is as fast as the fastest single option, within the noise between rounds (the large elementwise case moves
by 80 µs between rounds for `prefetch` and `--auto` alike; its `--auto` program is the `--prefetch` one). Every output equals the
interpreter's.

**How much is left to hide.** Each `--auto --dma=udma` program was also run with its copies taken out: every `nfc_dma_start`
replaced by an empty `asm` with a memory clobber (so the compiler cannot fold the loops on buffers it never sees written), every
`nfc_dma_wait` removed. It then computes on whatever the VTCM and the copy buffers hold: wrong values, but the compute alone.
Without `B`'s staged copy only, the rows of `A` still copied (µs, fastest of 200, two rounds):

| case | `--auto --dma=udma` | without the copy of `B` | without any copy |
|---|---:|---:|---:|
| matmul [16,128]@[128,256] | 105 / 105 | 105 / 105 | 103 / 103 |
| matmul, K×8 | 627 / 628 | 598 / 598 | 595 / 595 |
| numpy layer, K×8 | 628 / 629 | 596 / 596 | 595 / 595 |

- **The matmuls are compute-bound now.** With `B` in VTCM the K×8 matmul's loops take 595 µs (4.2 M int32 multiply-adds, 7 per
  ns). The double-buffered rows of `A` are hidden (598 vs 595). What is not hidden is the copy of `B`: staged whole before the loops,
  it waits about 30 µs, 5% of the run. That is all overlapping could still win here; the rest is the arithmetic (`--tile`, `vrmpy`,
  more threads). With `B` read from DDR instead (the `udma` column above) the same loops take 1,034 to 1,115 µs with their copies
  taken out: there the loads of `B`, not the arithmetic, were the bound, which is why staging it paid 3×.
- **The streaming elementwise case is memory-bound.** Its arithmetic is about 16 K vectors of a multiply, an add and a max; its
  data, 4 MB read and 2 MB written, takes 240 to 320 µs at the engine's 18.8 to 25 GB/s. `--auto` (its `--prefetch` program)
  takes 425 to 515 µs, so the compute is already hidden behind the transfer, and what is left is the transfer's own rate (more
  copies in flight, the output's write), not overlap. The `--dma=udma` program with its copies taken out still takes 550 µs: the
  `r` row and the 2 MB of stores bound it.

**`B` in chunks.** Staging `B` in chunks of 256 rows (256 KB), two in VTCM at a time with the next copied while the loops compute on
this one (`docs/notes/uop-kernel-script.md`, "Operands staged in VTCM"), leaves only the first chunk's copy exposed, and stages a
`B` larger than the VTCM the program is given (2 MB here):

| case | hvx | udma | `--auto --dma=udma`, `B` whole | `--auto --dma=udma`, `B` in chunks |
|---|---:|---:|---:|---:|
| matmul, K×8 (B 1 MB) | 1968 / 1790 | 1568 / 1475 | 628 / 628 | **612 / 612** |
| numpy layer, K×8 (w 1 MB) | 1728 / 1977 | 1378 / 1511 | 628 / 629 | **613 / 613** |
| matmul [16,4096]@[4096,256] (B 4 MB) | 30184 / 25809 | 18208 / 19315 | 20263 / 18819 (not staged: too large) | **2293 / 2288** |

The K×8 matmul gains 16 µs of the 33 its copies cost over the bare loops (612 against 595; the rest is the first chunk and four
passes over the rows instead of one). The K×32 matmul, which whole staging cannot fit, runs 11× faster than plain HVX and 8× faster
than `--dma=udma`, at 0.56 µs per row of `B` against 0.60 for the K×8 one: its copies are hidden. Every output equals the
interpreter's. With the copy shim instead of the engine (`--overlap=dma --vtcm`) the chunks are slower than `B` whole (about 1,015
against 891 µs on K×8): the shim's copy is the core's own work, so there is nothing to overlap, and the rows of `A` are no longer
copied either.

**The engine's bandwidth**, 16 MB from cached DDR, 64 KB descriptors:

| transfer | GB/s |
|---|---:|
| user DMA DDR → VTCM, one chain | 23.5 |
| user DMA DDR → VTCM, 3 descriptors in flight (64 KB), done bits polled with `dmpoll` | 26 to 28 |
| user DMA DDR → DDR | 18 to 19 |
| HVX loads with `l2fetch` 64 KB ahead | 18.8 |
| HVX loads, no prefetch | 6 to 7 |

- **The cache-bypass bits** (28, 29) on a DDR → VTCM descriptor fail the call with `AEE_EBADPERMS` in the unsigned PD.
- **A done bit can stay clear forever.** Copies queued in a window, each new one once the oldest's done bit (word 1, bit 31) is set,
  stalled at the first wait when the VTCM had not been touched by the core: the engine stays busy (`dmpoll` 0x21) and the bit never
  sets, with or without `dcinva` on the descriptor's line. Executing `dmpoll` inside the spin, or touching the VTCM pages first,
  removes the stall. It looks like a translation miss the engine waits on until the thread executes a DMA instruction; `dmwait`
  services it, so `--dma=udma`, which only waits with `dmwait`, is not affected. A loop that polls done bits must execute `dmpoll`.
  A single descriptor's done bit is seen by the issuing thread and by another thread.

## What follows

- **int8: done for the matmul** (above), one `vrmpy` per packet in its loop, and the quantization operators are in `hir`
  (QuantizeLinear, DequantizeLinear, MatMulInteger, QLinearMatMul), so imported models produce int8 nodes. Next: materializing a
  QuantizeLinear that feeds a matmul (the script inlines it there today); uint8; int16.
- **Overlapping transfer with compute** (`docs/notes/transfer-compute-overlap.md`) pays off once the arithmetic is that cheap and the
  data no longer fits in cache. Packet counts cannot show it; the device run above does, for matmuls that miss in L2. `B` in
  VTCM (`--vtcm`) is done: 3× on the K×8 matmul, `--auto` chooses among the options per kernel, and `B` is staged in chunks
  (a `B` larger than the VTCM too, 11× on a 4 MB one). The matmuls are now compute-bound (above, "How much is left to hide").
- **Tiling should be chosen per kernel** (by a cost model or by measuring), not always on.
