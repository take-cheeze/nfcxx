# Hexagon cDSP worker (`onnx-remote-hexagon-worker`)

Runs the `tghx-<arch>` programs that `scripts/uopgen/targets/dsp_graph.rb` emits (`tools/hexagon-llm`) on a Snapdragon's cDSP
over FastRPC. Moved from onnxsim's `tools/onnx-remote` at onnxsim/onnxsim#2400 (b5e0c853: FastRPC latency QoS, optional rpcmem
I/O, 2 GB messages), so that the worker's FastRPC stub and every program's skel come from one IDL.

```sh
build.sh OUT --board radxa@192.168.0.19 --ssh-pass radxa   # stage here (qaic stub from dsp_graph.rb's IDL), g++ on the board
check.sh                                                     # host: syntax against test/stub, the stub against the IDL
```

`build.sh` needs `HEXAGON_SDK_ROOT` (qaic, `incs/remote.h`). It writes the IDL (`UopGen::DSPGraph.emit_tg_graph_idl`), runs qaic
for `tg_graph.h` / `tg_graph_stub.c`, stages them with the worker, the vendored transport and the SDK's `incs`, and builds on the
board (`build_here.sh`: gcc for the stub, g++ -std=c++17, `-lcdsprpc` from `/usr/lib/aarch64-linux-gnu`), or here with
`--cross` and `CXX` / `CC` / `LDFLAGS`. The binary lands in `~/onnx-remote/worker-nfcxx/` on the board; the board's standard
worker is `~/onnx-remote/worker/onnx-remote-hexagon-worker` (`/mnt/data/cache/claude-work/plamo-q8b/q4bench/worker.sh` starts it).

## Unloading and stopping

- `unload` (`onnx_remote_client.Client.unload(artifact_id=...)`, without an id every program) closes programs. The memory is back
  within about 0.3 s once the last one is closed; a skel built since `tg_graph_close` frees its weights, buffers and threads gives
  them back on its own too.
- Stop the worker with SIGTERM or SIGINT, not SIGKILL. It finishes the request under way, closes its programs and exits. When it
  dies during a FastRPC call (one is always pending, in libcdsprpc's listener), the kernel driver keeps the DSP heap and its place
  in the DSP's 32-bit address space until a reboot. PLaMo 3's 1.36 GB then loads no more: "weight upload failed: -2147482622".
- One DSP process has room for some 39 programs of 4 threads. `load_compiled` starts the threads and takes the buffers, so running
  out shows there: the worker then unloads the other programs and tries once more. A client whose program was unloaded gets
  "compiled artifact is not attached" and loads it again.

The section below is onnxsim's README section on this worker as it was at b5e0c853 (its paths are onnxsim's of that time; the
tinygrad bridge scripts it names were since moved to nfcxx's `tools/hexagon-llm` or retired).

## Hexagon cDSP worker (tinygrad-generated v65 programs)

`remote_hexagon_worker.cpp` is the runner for `tghx-v65` artifacts: whole ONNX models compiled by the tinygrad fork into one
standalone Hexagon v65 program (the Snapdragon 845's cDSP class; newer cDSPs run it too). The compiler side is
`scripts/android/tinygrad_hexagon_bridge/openpilot_v65/compile_v65.sh`, a `--command` for `onnx-remote-compiler`. It runs the
tinygrad capture, checks the emitted program bit for bit under qemu, builds the FastRPC skel, and packs the skel, the weights
and a plain-text I/O contract. The artifact is a small little-endian container, so the worker needs no JSON or archive library.

```sh
onnx-remote-compiler --port 39502 --cache-dir ~/.cache/onnxsim-v65 --target hexagon-v65 \
  --compiler-id "tinygrad-$(git -C "$TINYGRAD_ROOT" rev-parse --short HEAD)" --command '.../openpilot_v65/compile_v65.sh {input} {output} {manifest}'
.../openpilot_v65/build_worker.sh out/          # Android aarch64: NDK + the Hexagon SDK's qaic and libcdsprpc
CLIENT=build/onnx-remote/onnx-remote-client .../openpilot_v65/e2e.sh out/onnx-remote-hexagon-worker model.onnx \
  --input-raw 2:1,1382400:img.bin --input-raw 1:1,3:calib.bin --dump out.bin --iters 5
```

The compiler's cache does not see the tinygrad checkout behind the command, so include its commit in `--compiler-id`.
`load_compiled` writes the skel as `tg_graph_<id>.so` into `--cache-dir` (put on `ADSP_LIBRARY_PATH` at startup), opens it in
an unsigned PD, and uploads the weights once in 8 MB chunks. Several programs can be resident at once. `run_compiled` takes
the ONNX inputs in graph order (FLOAT or UINT8, exact sizes), leaves out inputs the program never reads, and returns every
ONNX output as float32 in graph order. `--threads N` overrides the DSP thread count baked into the program. `Summary`
profiling reports the DSP-side run time; `Detailed` adds one event per kernel call. `onnx-remote-client --compile-run` drives
compile, `load_compiled` and `run_compiled` against separate compiler and runner endpoints and can compare or dump the outputs.

A `run_compiled` whose artifact id is `a+b+...` is a chain. It runs the loaded programs `a`, `b`, ... in turn within one
request. Each program gets the request's inputs, except that input 0 is the previous program's output 0, so the programs must
agree on that tensor's dtype and size. The reply holds the last program's outputs and every program's profile events, each
detail starting with its program's id. A model split into layer-group programs then costs one transport round trip per
step instead of one per program. On the Xiaomi 12S over `adb forward`, PLaMo 3's six programs went from 0.14 s of transfer per
step to 0.03 s (`scripts/android/tinygrad_hexagon_bridge/plamo3/README.md`).

FastRPC latency: every `tg_graph_run` pays for the Arm CPUs waking from deep idle while the program ran. `--rpc-latency`
(default `pm`; `adaptive`, `poll[:US]`, `off`) requests libcdsprpc's latency QoS (`DSPRPC_CONTROL_LATENCY`) on each program
handle. Measured on a Radxa Dragon Q8B with PLaMo 3 (four chained programs, 86 ms of DSP time a pass; FastRPC overhead =
the worker's `tg_graph_run` wall time minus the DSP's own, median of 30 passes, a reboot before each):

| worker | FastRPC overhead a pass |
|---|---:|
| `--rpc-latency off` | 11.3 ms |
| `--rpc-latency pm` / `adaptive` | 9.7 ms |
| `--rpc-latency poll:5000` (refused after the first handle) | 10.6 ms |
| `off` + the board pinned (nfcxx `tools/hexagon-llm/common/board_low_latency.sh`, root) | 3.0 ms |
| `pm` + pinned | 2.8 ms |

`--rpcmem` passes the input and output buffers as rpcmem (ION) buffers kept per program instead of heap copies; it measured
the same (10.2 against 10.3 ms), so it is off by default. Messages (and so artifacts) may be up to 2 GB, so a whole decoder
of ~1.4 GB loads as one program; the worker holds the message and the decoded artifact while it uploads the weights.

### v68+ cDSPs (`tghx-v69`: qfloat HVX, HMX)

The same worker runs programs built for newer cDSPs. The artifact is the same container with the `tg_graph` ABI, and its
magic names the arch (`TGHXV69\0`). `scripts/android/tinygrad_hexagon_bridge/onnx_remote/compile_v69.sh` is the compiler
command. It drives the tinygrad fork's `examples/dsp_graph_onnx.py` (branch `bevformer-onnx-remote`, commit `9edd28d9e` at the time of writing), which captures any
ONNX model's kernels without running them, since qemu can't run qfloat or HMX code. It then emits them with the v65 path's
emitter and skel, extended for HMX: the skel votes HMX power, takes VTCM + the HMX context for each run and holds the HMX
lock on its graph thread. Kernels and skel are built with the Hexagon SDK's `hexagon-clang`.

```sh
HMX=1 QDQ_HMX=1 HMX_VTCM_KB=4096 TINYGRAD_ROOT=... HEXAGON_SDK_ROOT=... HEXAGON_TOOLCHAIN=... \
onnx-remote-compiler --port 39503 --cache-dir ~/.cache/onnxsim-v69 --target hexagon-v69 \
  --compiler-id "tinygrad-$(git -C "$TINYGRAD_ROOT" rev-parse --short HEAD)-hmx4096" --command '.../onnx_remote/compile_v69.sh {input} {output} {manifest}'
CLIENT=build/onnx-remote/onnx-remote-client COMPILER_PORT=39503 .../openpilot_v65/e2e.sh out/onnx-remote-hexagon-worker backbone1.q8.onnx \
  --input-raw 2:1,480,800,3:img.bin --dump out.bin --iters 5 --profile
python3 .../onnx_remote/check_outputs.py backbone1.q8.onnx out.bin --input-raw 2:1,480,800,3:img.bin
```

The compiler service's environment is part of the program, so put it in `--compiler-id`: `HMX=1 QDQ_HMX=1` lowers int8 QDQ
graphs onto HMX, `HMX_VTCM_KB` sets the tile pool, and `DSP_THREADS` (default 4) sets the HVX thread pool. HMX kernels always
run on the graph thread. There is no compile-time check, so `check_outputs.py` compares the dumped outputs with
onnxruntime. Measured on a Xiaomi 12S (V69, 4 threads):

| model | load | run, DSP / RPC-inclusive | vs onnxruntime |
|---|---:|---:|---|
| BEVFormer-tiny int8 backbone, one camera (`backbone1.q8.onnx`, HMX) | 0.81 s | 308 / 347 ms | 0 of 96000 differ |
| BEVFormer-tiny encoder, 1 layer (`enc1.sim.onnx`, fp32, GridSample) | 0.29 s | 319 / 564 ms | max rel 8.0e-7 |
| BEVFormer-tiny encoder, 3 layers (`enc3.sim.onnx`) | 0.47 s | 959 / 1198 ms | max rel 3.5e-6 |
| BEVFormer-tiny decoder (`decoder.sim.onnx`, fp32, 6 GridSamples) | 0.71 s | 1151 / 1234 ms | max rel 3.1e-6 |
| one 3x3 float conv, 64 -> 64 channels, 30 x 50 | 56 ms | 351 / 376 ms | max rel 8.6e-7 |

The fork's ONNX importer has `GridSample` (2-D bilinear, zero padding) for these. The driver sets layout choices that keep the
generated kernels' vector lanes on unit-stride axes; each is a tinygrad env flag, off in tinygrad itself, on in
`dsp_graph_onnx.py` (`FLAG=0` turns one off). Each row shows the cumulative DSP time (decoder / encoder layer / 3-layer
encoder) after adding that change, in the order they were added:

| change | decoder | encoder layer | 3-layer encoder |
|---|---:|---:|---:|
| none (first working build) | 25.4 s | 11.3 s | |
| `GEMM_PRETRANSPOSE`: constant `transB=1` Gemm weights stored transposed (kept (N, K), the output lanes read them one scalar at a time) | 3.39 s | 0.91 s | 3.55 s |
| `SOFTMAX_CONTIGUOUS` + `HVX_UPCAST_ODD`: softmax not fused into P @ V; an axis like 900 takes a 100-lane upcast (largest divisor up to the lane budget) instead of 4 lanes, on unit-stride axes only | 1.84 s | 0.96 s | 3.71 s |
| `MATMUL_CONTIGUOUS` + `TRANSPOSE_CONTIGUOUS`: Gemm products and Transposes realized, so consumers don't read them through strided views | 1.19 s | 0.39 s | 1.23 s |
| `REDUCE_TWO_STAGE`: last-axis reductions (LayerNorm, softmax) as 32-lane partial sums, then the 32 | 1.12 s | 0.32 s | 0.97 s |

Tried and not kept: `MATMUL_CONTIGUOUS` alone slowed the decoder (1.84 -> 3.18 s: Q @ K^T read K through the transpose view)
until `TRANSPOSE_CONTIGUOUS` came with it; register blocking over a matmul's rows (5 rows x 128 lanes per step) made the Gemms
and attention much slower (decoder 7.8 s). The float paths are still far from the hand-written MSDA pipeline
(`scripts/android/vision_models/bevformer_tiny/msda_hvx`, about 90 ms per frame): the largest kernels now are the
fp32 Gemms at about 12 GMAC/s.

**fp16 Gemms on the HMX (`GEMM_FP16=1`, opt-in).** In the compiler service's environment, every fp32 Gemm runs on the HMX in
fp16: the operands are cast to fp16 and padded to whole 32 x 32 tiles, HMX accumulates internally, and the product is rounded
to fp16 once before the cast back and the bias add in fp32. It changes the numerics, so compare with a looser threshold
(`check_outputs.py ... --rtol 2e-3`):

| model | fp32 (HVX) | `GEMM_FP16=1` (HMX) | vs onnxruntime with `GEMM_FP16=1` |
|---|---:|---:|---|
| decoder | 1151 ms | 581 ms | max rel 6.0e-4, cos 1.000000 |
| encoder, 1 layer | 319 ms | 143 ms | max rel 3.3e-4, cos 0.9999998 |
| encoder, 3 layers | 959 ms | 450 ms | max rel 1.2e-3, cos 0.99999994 |

A 2500x256x256 Gemm takes about 1.1 ms this way (0.7 ms of it on the HMX), against about 14 ms on the HVX in fp32. Getting
there took several fixes in the fork; each of these was slow and/or wrong on the phone:
- the casts fused into the HMX kernel's tile packing;
- the cast back fused into its output epilogue;
- tinygrad's own padding of a tensor-core axis;
- the pad done in the same kernel as a fused ReLU;
- the v65 qemu mock's fp16 workarounds leaking into v69 captures.

One bug remains in the fork's HMX lowering: a single 32-row M tile with several K tiles gives wrong results (cos 0.71, in
hexagon-sim too). `GEMM_FP16` avoids it by padding M to at least 64 rows.

**The hand MSDA kernel as an ONNX op (`onnxsim::MSDA`).** `scripts/android/vision_models/bevformer_tiny/msda_hvx/export_msda_op.py`
exports the encoder and decoder with each deformable-attention span (sampling grid -> GridSample -> attention weights -> sum
over points -> average over visible cameras) as one `onnxsim::MSDA` node. It checks that export against `model.py`'s own
forward in torch. The fork's ONNX importer lowers that node on the DSP to one call of the hand-written kernel
(`msda_kernel.h`, its HVX qf32 body), with the queries split across `DSP_THREADS`; on other devices it uses GridSample. The rest
of the graph is the usual generated code. onnxruntime has no MSDA, so `check_outputs.py --ref-model` takes the reference from the
plain export (`<piece>.sim.onnx`) on the same inputs. With `GEMM_FP16=1` too:

| model | GridSample (above) | `onnxsim::MSDA` | vs onnxruntime on the plain export |
|---|---:|---:|---|
| decoder (`decoder.msda.onnx`) | 581 ms | 528 ms | max rel 6.0e-4, cos 1.000000 |
| encoder, 1 layer (`enc1.msda.onnx`) | 143 ms | 77 ms | max rel 3.3e-4, cos 0.9999998 |
| encoder, 3 layers (`enc3.msda.onnx`) | 450 ms | 266 ms | max rel 8.4e-4, cos 0.99999994 |

```sh
python3 .../bevformer_tiny/msda_hvx/export_msda_op.py enc3 --ckpt <checkpoint.pth> --work work
python3 .../onnx_remote/check_outputs.py work/enc3.msda.onnx out.bin --input-raw ... --ref-model work/enc3.sim.onnx --rtol 2e-3
```

**Attention on the HMX, with hand-written glue.** With `GEMM_FP16=1`, MatMul (batched too) also takes the fp16 HMX path. That
alone made the decoder slower (528 -> 1194 ms). The two HMX products of each self-attention layer took 11 ms, but the glue
around them was generated and slow. Zero-padding the 8 x 900 x 900 probabilities to whole tiles took 129 ms, and the softmax
read the padded product through a slice view. Two hand-written HVX kernels in the fork replace that glue on the DSP:
- a row copy for the zero pad;
- an fp16 softmax: when a last-axis Softmax reads a `GEMM_FP16` product, it runs on the padded fp16 product and writes the
  padded fp16 probabilities that the next product (P @ V) takes directly.

Each decoder layer's attention glue went from about 45 ms to 3.6 ms. Two more changes help the encoder:
- `HVX_UPCAST_ELEMWISE`, now a default in `dsp_graph_onnx.py`: the fp16 cast of temporal attention's concat(prev_bev, query)
  ran fully scalar, 17 ms per layer;
- a third hand kernel for softmax over 2, 4 or 8 floats (the sampling points' weights). It deals 32 groups into R vectors,
  computes lane-wise and shuffles back. The generated max and sum read each group at stride R, which HVX does as scalar gathers.

DSP time with `onnxsim::MSDA` and `GEMM_FP16=1`, each column adding to the one before:

| model | MSDA | + attention glue | + `HVX_UPCAST_ELEMWISE` | + small softmax | vs onnxruntime on the plain export |
|---|---:|---:|---:|---:|---|
| decoder | 528 ms | 165 ms | 164 ms | 156 ms | max rel 9.8e-4 |
| encoder, 1 layer | 77 ms | 77 ms | 57 ms | 40 ms | max rel 3.2e-4 |
| encoder, 3 layers | 266 ms | 235 ms | 162 ms | 118 ms | max rel 1.2e-3 |

The attention softmax computes exp in fp16 and the row sum in qf32. Probabilities below 2^-13 of the row's largest become 0. On
hexagon-sim its maximum absolute error is 1e-3 against fp32 on the same fp16 inputs.

**Fused attention in VTCM.** After the glue above, the decoder's attention was still about 14 ms per layer. Most of it was P @ V
(8 ms), which packed each of P's 6728 activation tiles from DRAM. A hand kernel in the fork
(`test/external/dsp/hand/attn/`) keeps everything between the two products in VTCM:
- per head, K^T and V are packed into VTCM tiles once;
- per 32-query block, the HMX writes S = Q K^T into VTCM tiles;
- the softmax runs on those tiles in place, in the HMX tile layout (one vector is an interleaved row pair);
- the tiles are then P @ V's activation tiles as they are, in one `:deep` span.

An HMX call runs on the graph thread, so the kernel is split per head into three calls: an HMX call for S, the softmax on the
4-thread HVX pool, and an HMX call for P @ V. The pooled call gets the VTCM address through a small token buffer, because a
kernel that mentions the HMX runs under its lock, off the pool. Each query block's tiles sit in their own 64 KB VTCM slot,
because an HMX operand span that crosses a 256 KB window page-faults on the phone. On hexagon-sim, at 8 heads x 900 x 900, the
fused single-call form takes 12.3 M cycles: 3.0 M for the HMX products and packing, the rest for the single-thread softmax.
`HMX_ATTN=1` keeps that form; `HMX_ATTN=0` turns both off.

| model | before | fused, one call (`HMX_ATTN=1`) | split, softmax on 4 threads (default) | vs onnxruntime on the plain export |
|---|---:|---:|---:|---|
| decoder | 156 ms | 115 ms | 88 ms | max rel 1.15e-3 |

The encoders have no Q K^T attention and are unchanged (41 / 111 ms).

The capture runs no kernels, so any value the importer reads on the host must exist before the capture. `dsp_graph_onnx.py`
reads the small constants' values first (Gather indices, Split sizes). Before this, the 3-layer encoder's scalar Gather indices
on its merged `value_proj` output all read as 0, so every layer sampled layer 0's camera maps (cos 0.59).

**Hand kernels replaced by generated code.** Three of the hand kernels above are now tinygrad-generated by default; the
`HAND_*` variables bring the hand ones back.
- *Small softmax* (`HAND_SOFTMAX_GRP=1` for the hand kernel). The group max and sum over 2, 4 or 8 floats are spelled as
  elementwise ops over the R lanes instead of reductions. That gives two elementwise kernels, `e = exp(x - max)` and
  `e * 1 / sum`, with the groups read as register shuffles. The reduce form computed the exp twice. On hexagon-sim, 160K
  floats: R=2 0.98 M cycles (hand 1.14 M), R=4 1.06 M (0.82 M), R=8 1.22 M (0.64 M).
- *Row pads before an HMX product* (`HAND_ROWCOPY=1`). They are a plain pad, as fast as the hand copy. A column pad that ends
  inside a 64-lane vector (900 -> 928 columns) was 60x slower generated and still takes the hand copy; BEVFormer has none
  left, because the attention takes K^T unpadded.
- *The attention's VTCM state*. The split attention keeps S in VTCM across three calls, which the scheduler can't see. An
  unrelated HMX Gemm placed between them overwrote the tiles (decoder cls off by 13%). `dsp_graph_onnx.py` now keeps each
  head's calls adjacent.

An HMX A operand read once (P @ V without the fused attention) now gets its whole K panel prefetched; before, the prefetch
fetched the tile 32 rows down. That took P @ V from 7.3 to 6.2 ms per call.

| model | hand kernels | generated (default) | vs onnxruntime on the plain export |
|---|---:|---:|---|
| decoder | 88 ms | 84.0 ms | max rel 1.15e-3 |
| encoder, 1 layer | 41 ms | 40.8 ms | max rel 3.2e-4 |
| encoder, 3 layers | 111 ms | 111.5 ms | max rel 1.2e-3 |

Still hand-written:
- *The attention.* Generated (`HMX_ATTN=0`), the decoder takes 136 ms, because S and P make a 13.8 MB round trip through
  DRAM per layer.
- *MSDA.* Generated (`HAND_MSDA=0`, the GridSample form), the decoder's sampling is 1.8 ms per call against 1.6 by hand
  (decoder 87.6 ms). The encoder's camera sampling (6 maps, 8 points, visibility mask) is 36.9 ms against 6.3 ms, and its
  temporal sampling 12.4 against 7.1 ms. A form split like the hand kernel was also tried:
  - one elementwise kernel computes each tap's row and weight;
  - a second gathers one 128-byte row per tap.

  Its gather alone took 22.8 ms. The hand kernel skips the cameras a query doesn't see and the taps that fall outside the map.
  A BEVFormer query sees 1-2 of the 6 cameras, and a static generated kernel samples all 6 with weight 0. Also, the vector
  floor / float -> int helpers (`HVX_REVEC_CMP=1`) gave wrong results on the phone: there HVX float math is qf32, which
  hexagon-sim doesn't model.

**Intermediates in VTCM, placed by the graph.** A kernel can't keep data in VTCM for a later kernel, because it doesn't know
what runs in between. The graph emitter does know:
- each buffer's live range over the call order;
- which calls use the HMX tile pool;
- how each kernel reads and writes each buffer (from its source).

It now places intermediates in a VTCM arena past the tile pool (`DSP_GRAPH_VTCM_KB`), which no kernel touches. Placement is
first fit over live ranges, with the most calls per byte first. Only buffers that some single call writes whole qualify, and
only if every kernel touches them as whole HVX vectors or through the HMX pack/store helpers. VTCM has no L1, so a buffer
read with 16-byte `float4` loads ran 40% slower there and stays in DDR. Hand kernels' buffers stay in DDR too.

The skel acquires the tile pool plus the arena on every run. A cDSP that grants less runs those buffers from one DDR block:
the results are the same, only slower. `dsp_graph_onnx.py` sizes the arena to what the tile pool leaves of
`DSP_VTCM_TOTAL_KB` (default 8192, the V69's). A 3 MB tile pool (`HMX_VTCM_KB=3072`) with a 5 MB arena measured best; the
split attention needs 2.1 MB of the pool.

The same round fixed two issues found along the way:
- A threaded kernel whose buffer numbering skips one declares its core id before its last buffer. The emitter used to pass
  the core id last, which faulted on the phone.
- A reduction over 960 fp16 values with a per-column bias took the rows as its vector lanes, which made every load a
  2-byte gather.

| model | before | VTCM arena (`HMX_VTCM_KB=3072`) | vs onnxruntime on the plain export |
|---|---:|---:|---|
| decoder | 84.0 ms | 61.7 ms | max rel 1.15e-3 |
| encoder, 1 layer | 40.8 ms | 34.0 ms | max rel 3.2e-4 |
| encoder, 3 layers | 111.5 ms | 101.3 ms | max rel 1.2e-3 |

`HMX_ATTN=3` runs the decoder attention as generated kernels, one head at a time, so a head's S^T and P^T fit the arena:
- S^T = K Q^T on the HMX;
- the softmax over S^T's rows, as vector reductions with an fp16 exp computed once;
- O^T = V^T P^T on the HMX.

It passes but takes 199 ms against 62 ms for the hand attention. About 13 ms per layer is the heads themselves; another
~15 ms per layer goes to the q / k / v transposes and assembling the heads, which codegen rendered as scalar copies.

A transposing copy now upcasts both of its axes by 32 (`HVX_TRANSPOSE`). Loads and stores are whole rows, and the transpose
happens in registers. On hexagon-sim a per-head 900 x 32 float -> 32 x 960 fp16 copy went from 11.0 M to 1.9 M cycles; its
values are within one fp16 ulp, because the vector float -> half conversion rounds a few values differently. The kernel
spills a 97 KB frame, which overran the 96 KB pool-thread stacks and faulted the PD, so the stacks are now 192 KB. With this,
`HMX_ATTN=3` takes the decoder from 199 to 174 ms. The default path has no such copy and is unchanged.

The same phone ran ~4% slower on the second day for identical programs, so compare runs from one session only.

**Threading the kernels the pool skipped.** A small phone-side test loop found two kinds of kernel running on one thread: a
one-op ONNX model run through onnx-remote, like the full models, and then compiled locally to read the kernel.
- *No axis divides by the pool size.* BEVFormer's LayerNorm second stage reduces 2500 rows, and after a 4-row upcast 625 = 5^4
  are left, which no thread count from 2 to 4 divides. The pool already strides a kernel's slices over its threads, so such a
  kernel now takes more slices than threads when they spread evenly (25 slices over 4 threads, 89%): 0.7 -> 0.2 ms per call.
- *Few elements, each expensive.* The threading threshold counted elements as if each were cheap. It is now weighted by the
  kernel's arithmetic, with transcendentals and reciprocals counted 20 times. The decoder's inverse sigmoid of its reference
  points (2700 values, an exp, two reciprocals and a log polynomial each, scalar) took 1.2 ms on one thread.

Both apply to v68+ programs only. Also in this round: a pure splat of a loaded lane no longer goes through the lane gather (a
regression from the lane-gather commit that the unit tests caught). A butterfly transpose network for the columns of a 32 x 32
block of vectors is in place too: 1.0 M -> 67 K cycles for a 2560 x 32 row sum on hexagon-sim. BEVFormer's row sums have 2500
or 900 rows, though, so it isn't used in these models yet.

| model | before | threading (`HMX_VTCM_KB=3072`) | vs onnxruntime on the plain export |
|---|---:|---:|---|
| decoder | 63.5 ms | 59.3 ms | max rel 1.15e-3 |
| encoder, 1 layer | 35.8 ms | 32.5 ms | max rel 3.2e-4 |
| encoder, 3 layers | 105.8 ms | 95.4 ms | max rel 1.2e-3 |

The "before" column is the same day's run of the previous fork commit.

**Transposes, call order and VTCM placement.** Another round, again measured with one-op micro models on the phone:
- *Odd-sized transposes.* A transposing copy whose swapped axis isn't a multiple of 32 (the camera maps, 6 x 256 x 375 ->
  6 x 375 x 256) now runs in three parts: the multiple-of-32 part and the last 32 (overlapping), each through the 32 x 32
  transpose network, then a concatenation. 6.2 -> 0.61 ms. The concatenation needed one more renderer fix: a select whose
  condition is the same scalar in every lane is now one vector select, not 128 lane selects (2.1 -> 0.2 ms).
- *VTCM ranking.* Candidates are ranked by uses per byte-call of VTCM held, so small buffers read twice 200 calls apart no
  longer block the arena.
- *Call order.* The capture runs every kernel as early as possible, so a producer near the start could feed a consumer 70 calls
  later. A pass now sinks each call to just before its first dependent, comparing byte ranges within buffers.
- *Buffer reuse.* tinygrad's own memory planner aliased unrelated tensors, which created false dependencies between calls. It is
  now off (`NO_MEMORY_PLANNER=1`), and the emitter plans DDR reuse by liveness after the reordering (`DSP_GRAPH_REUSE=1`). The
  3-layer encoder's scratch went from 108 to 37 MB.
- *Hand kernels in VTCM.* A hand kernel can declare which of its buffers it reads only as whole HVX vectors
  (`/* vtcm-params: 1 */`). MSDA declares its value maps, and those are placed first. Per MSDA call: decoder 1.6 -> 0.83 ms,
  two-frame temporal 6.5 -> 3.2 ms, cameras 6.0 -> 4.3 ms.

| model | before | now (`HMX_VTCM_KB=3072`) | vs onnxruntime on the plain export |
|---|---:|---:|---|
| decoder | 59.3 ms | 44.7 ms | max rel 1.15e-3 |
| encoder, 1 layer | 32.5 ms | 20.7 ms | max rel 3.2e-4 |
| encoder, 3 layers | 95.4 ms | 60.6 ms | max rel 1.2e-3 |

At the start of this series (fused hand attention, before the VTCM arena) the same three took 84 / 41 / 111 ms.

**Generated attention.** The decoder's self-attention can also run as generated kernels (`HMX_ATTN=3`, opt-in), head by head
and transposed: S^T = K Q^T on the HMX, softmax over S^T's rows, O^T = V^T P^T on the HMX. This round took it from 128 to
52 ms. Most of the gain came from these changes:
- *Operands from the projections.* The ONNX graph's realized (8, 900, 32) and (8, 32, 900) copies are read through back to
  the (900, 256) projection outputs. Each operand is then one fp32 row copy or 32 x 32 block transpose, cast to fp16 last. Each
  had been a second transposing copy over rows of 900 values (2.9 ms each, 13 ms per layer).
- *Softmax.* The max shift runs in fp16 and the exp is computed in place over S^T, so each head needs one 1.8 MB VTCM region. A
  row of ones in V^T gives each query's sum of exp from the P V product itself, so there is no normalization pass. The fp16 exp2
  helper now keeps its polynomial in qf16, as the hand softmax does: 0.39 -> 0.18 ms per head.
- *Output.* Each head's O^T and its sums are stored into rows of one buffer, then one block transpose divides and writes
  (900, 256).
- *HMX output pairing.* When every B tile is cached by the inner tile loop, two adjacent output tiles are now computed together
  and written as full 128-byte rows. S^T went from 0.385 to 0.18 ms per head, and the decoder's other generated Gemms from 15
  to 11 ms. Those Gemms are what sped up the default build too.
- *VTCM.* A buffer left out may now take the place of overlapping ones that carry less traffic (uses x bytes). The graph also
  hoists calls that don't depend on an HMX-to-HMX chain out of it: call sinking had put the V projection between a layer's
  first S^T and its P V.

| model | before | now, hand attention (default) | `HMX_ATTN=3` | vs onnxruntime on the plain export |
|---|---:|---:|---:|---|
| decoder | 44.7 ms | 40.5 ms | 51.9 ms | max rel 1.15e-3 |
| encoder, 1 layer | 20.7 ms | 18.6 ms | | max rel 3.2e-4 |
| encoder, 3 layers | 60.6 ms | 53.8 ms | | max rel 1.2e-3 |

The hand attention keeps S in the HMX tile layout from its S call through the softmax to P V, so it never converts S to
row-major or packs P (its S and P V calls take under 0.02 ms each per head). That is most of the remaining 0.3 ms per head.

**Raw-tile attention.** The generated attention now keeps S^T and P in the HMX tile layout too, which took `HMX_ATTN=3` from
51.9 to 42.7 ms. Converting S^T's tiles to rows had been ~0.125 of the 0.18 ms S^T call per head. Tinygrad's tensor cores
don't apply when the tile layout is visible as a view (the key axis splits into row pairs and their parity), so the layout
lives below tinygrad:
- *Raw-tile buffers.* An fp16 buffer of 1024 k + 1000 elements is marked as raw tiles by its size. Tinygrad indexes it as a
  row-major matrix in both matmuls, so the tensor cores apply as usual. The HMX renderer writes the S^T tiles as they are,
  straight into VTCM (`__hmx_store_raw`), and P V reads P's K panel in place (`__hmx_mac_span_raw`). The softmax kernels read
  the same memory as `(query tiles, key tiles, 16 row pairs, 64 lanes)`: the max over the keys is a vector max over the row
  pairs, then a max over lane pairs. The sums come from a reduce over P, so V^T needs no ones row and P V only one M tile.
- *VTCM.* Raw-tile regions are placed first, 2 KB aligned. Calls that read them are pulled up to just after their last
  dependency: call sinking had moved a layer's last P V behind the other heads, its P missed the VTCM arena, and that P V
  copied its tiles in from DDR (0.3 ms instead of 0.05).
- *Deferred HMX output* (`HMX_DEFER`, now default). An output tile pair goes to a free VTCM slot pair and is converted to rows
  after the next tile's load pair is issued, instead of right after its own store. This helps every generated Gemm.
- *No prefetch on VTCM.* The emitter now writes kernels after placing regions. A kernel's `dcfetch` prefetches of parameters
  placed in VTCM become no-ops: VTCM isn't behind L2, and the exp over the tiles went from 0.165 to 0.137 ms per head.
- *Heuristic.* An elementwise kernel whose unit-stride axis fills whole HVX vectors no longer upcasts a broadcast axis for
  reuse when that makes its loads gathers. That upcast had run the exp and the max's broadcast copy scalar. A stack of
  per-head outputs keeps its upcast: a comparison reads its axis.

| model | before | now, hand attention (default) | `HMX_ATTN=3` | vs onnxruntime on the plain export |
|---|---:|---:|---:|---|
| decoder | 40.5 ms | 38.2 ms | 51.9 -> 42.7 ms | max rel 1.15e-3 (`HMX_ATTN=3`: 9.9e-4) |
| encoder, 1 layer | 18.6 ms | 18.0 ms | | max rel 3.2e-4 |
| encoder, 3 layers | 53.8 ms | 51.9 ms | | max rel 1.2e-3 |

Per head, the generated attention now spends about 0.14 ms on the exp, 0.05 ms each on the max and sum reduces, and 0.05 ms on
P V. Its S^T is below the profile's cutoff. The hand softmax does the max, exp, sum and normalization in one 0.215 ms pass over
the tiles, and that fusion is the remaining gap (about 0.1 ms per head).

**Generated attention by default.** The generated attention went from 0.34 to about 0.2 ms per head, under the hand path's
0.26 ms, so it is now the default: the decoder takes 36.5 ms with it and 37.9 ms with the hand kernels (`HMX_ATTN=2`, or 1
for the single fused call). The softmax still runs as separate kernels. Instead of fusing them, this round removed the work
and the stalls between the HMX operations:

| per head, V69 | before | now | what changed |
|---|---:|---:|---|
| S^T (HMX) | 50 us | 39 us | each raw tile's place computed from the loop counters, the VTCM check done once per call (it was a divide, a modulo and a range check, ~25 scalar packets between each store and the next load) |
| max | 45 us | 14 us | no key-padding bias: the max and the sums cover only the valid row pairs (N even), and the max is clamped at -15 so the padding keys' zero scores can't overflow the exp |
| exp | 137 us | 74 us | no bias load; fp16 exp2 kernels four vectors wide (`HVX_EW_EXP_LANES=256`): at two vectors the qf16 polynomial ran one HVX op per packet |
| P V (HMX) | 47 us | 31 us | each single output tile is converted to rows after the next tile's loads are issued (`HMX_DEFER_ONE`), and V^T's tiles are L2-prefetched |
| sums | 49 us | 30 us | fp16 over runs of up to 16 row pairs, then fp32. Summed in fp32 throughout, each row pair cost 7 packets: LLVM widens to a qf32 pair, re-interleaves the lanes and converts after every add |

The max and the sums now spread 30 rows over 4 threads as 15 slices instead of 3 threads (`HVX_THREAD_BALANCE`).

| model | before | now (generated attention) | hand attention (`HMX_ATTN=2`) | vs onnxruntime on the plain export |
|---|---:|---:|---:|---|
| decoder | 38.2 ms | 36.5 ms | 37.9 ms | max rel 1.22e-3 |
| encoder, 1 layer | 18.0 ms | 17.5 ms | | max rel 3.2e-4 |
| encoder, 3 layers | 51.9 ms | 50.8 ms | | max rel 1.2e-3 |

The encoders have no such attention; they gain from the deferred single-tile outputs and the thread balance in their own
Gemms and reduces. A one-layer attention micro model (Q/K/V projections of a 900 x 256 input, 8 heads of 32) shows every
per-head call in the profile, which the full decoder's 254-call cap hides. Building it exposed a separate bug, now fixed. LLVM
keeps a value widened from fp16 in qf32, and a multiply of it by a constant was never renormalized. A MatMul -> scalar Mul ->
head Transpose chain had the scale fused into the fp16 product's cast back, and came out with cos 0.007 on the phone (it is
exact in hexagon-sim). Such a multiply now goes through the sf barrier helper, as products of two computed values already did.

**HMX stalls and scalar kernels.** The decoder went from 36.5 to 29.6 ms. Most of the gain is in the generated HMX Gemms, where
the single thread waited on memory or did scalar work between HMX operations. Timing-only builds found each stall in one run:
the same build with one stage left out (no tile packing, no output conversion) gives wrong results, but its time is that
stage's cost.

| change | effect |
|---|---|
| One l2fetch at a time. An l2fetch issued while another is in flight replaces it, so the per-row prefetch boxes fetched little more than the last row. A row tile's whole A panel is now one box (the 64-bit form takes any panel), and the next row tile's panel is fetched right after it | decoder 36.5 -> 33.6 ms; the 2528-row value projection 0.5 -> 0.18 ms per call |
| A packed two K tiles per shuffle from aligned 128-byte rows, its slot sets alternating by row tile | -0.8 ms |
| Tile-pair output conversion as one halfword deal (`vdealvdd`) instead of two deals, two rotates and two predicated muxes; the flush loads four row pairs before storing | the 900-row projections 84 -> 66 us per call |
| The attention's sums from the HMX: V^T's row of ones gives them as one more output row, at the cost of a second M tile in P V | -14 us per head |
| P V's output tiles (raw-tile B) computed and converted in pairs | -6 us per head |
| `__hmx_begin` once per call instead of before every output tile, and the raw output's VTCM flag a local instead of a static reloaded after every asm store | S^T 35 -> 29 us per head |
| A scalar kernel weighs a vector's work per element when choosing threads. The decoder's reference-point updates (sigmoid / inverse sigmoid over 900 rows of a 10-wide tensor) ran on one or two threads | decoder 31.0 -> 29.6 ms |

| model | before | now | vs onnxruntime on the plain export |
|---|---:|---:|---|
| decoder | 36.5 ms | 29.6 ms | max rel 1.42e-3 |
| encoder, 1 layer | 17.5 ms | 15.5 ms | max rel 3.2e-4 |
| encoder, 3 layers | 50.8 ms | 46.0 ms | max rel 1.2e-3 |

Tried and dropped:
- *Raw-tile A operands.* A threaded producer wrote the HMX tile order, so the Gemm copied tiles instead of packing them. The
  producers cost what the packing saved (decoder 32.9 vs 32.6 ms, enc3 47.8 vs 47.2).
- *A degree-3 exp2 polynomial.* Its error is 1.3e-4 with fp16 coefficients, under fp16's half ulp, and it saved 8 us per head.
  But the decoder's class scores went past the 2e-3 tolerance (2.6e-3).
- *Vectorizing the reference-point kernels.* With stride-10 lane gathers and 30-lane transcendental helpers they were slower
  than scalar (0.5 vs 0.35 ms per call).

What remains in the decoder:
- the hand MSDA kernel, 5.1 ms;
- the attention's exp, 3.0 ms;
- fp32 -> fp16 casts in front of each projection, ~1.3 ms, and the attention's block transposes, ~1.7 ms. Both are
  DDR-bound copies that only multi-output kernels could fuse away.

**Data-dependent skipping in generated kernels.** The generated MSDA had no way to skip work. The hand kernel builds, per
query, the list of cameras that see it; BEVFormer's cameras see 19% of the (camera, query) pairs (2129 of the 2500 queries
are seen by one camera, 367 by two). The generated spatial cross-attention computed all six and multiplied by the mask.
The code generator now supports data-dependent skipping (`GATED_REDUCE`, on by default, generic):
- A sum over a loop of `where(g, t, 0)`, with `g` the same in every lane of a step, accumulates `t` under `g`: a gated
  accumulator store, an `IF` once linearized. This also applies when the term sits under a sum of unrolled terms.
- After linearizing, `sink_into_ifs` merges adjacent `IF` blocks under one gate (a vector store split into per-lane stores).
  It also moves into each `IF` the pure ops and loads of its own scope that only the block uses, so `t` is not computed when
  `g` is false.
- Memory coalescing groups gated stores by their gate, and a store's gate gets its load.

The generated MSDA (`HAND_MSDA=0`) now sums `where(visible[camera, query], term, 0)` over cameras and points, all cameras in
one GridSample. The cross-attention kernel's whole body runs inside `if (visible)`, and its accumulate is again one vector add
(the masked select had split the term into 32 scalar lanes).

| | before | now | hand MSDA (default) |
|---|---:|---:|---:|
| spatial cross-attention, per encoder layer | 61.4 ms | 21.1 ms | ~4.3 ms |
| encoder, 1 layer, generated MSDA | 83.8 ms | 43.2 ms | 15.5 ms |
| encoder, 3 layers, generated MSDA | 248.9 ms | 121.2 ms | 46.1 ms |

All pass against onnxruntime; the default build (hand MSDA) is unchanged. The hand kernel stays the default. The generated one
still computes each tap's location, floor and bilinear weights in scalar code, while the hand kernel does 32 sampling points
per vector. That is the next step toward parity, and the temporal self-attention (no mask, 14 ms per layer generated vs ~3.3
hand) needs it too.

**Generated MSDA: gathered buffers in VTCM, direct sampling.** Two smaller steps on the generated MSDA (`HAND_MSDA=0`):
- *Gathered parameters get VTCM first.* The renderer marks the parameters a kernel loads at addresses computed from loaded
  values (`/* vtcm-gathered: j */`), and the graph emitter weighs them like a hand kernel's declared `vtcm-params`. The value
  rows had lost the arena to plainer buffers: from DDR, every gathered 128-byte row is a cache miss.
- *Taps straight from the value rows.* Pixel `x = ref.x * W + off.x - 0.5`, with no per-point division (`off / (W, H)` had been
  a reciprocal for each point) and no GridSample layout round trip.

| generated MSDA | before | gathered in VTCM | + direct sampling |
|---|---:|---:|---:|
| spatial cross-attention, per layer | 21.1 ms | 18.9 ms | 18.2 ms |
| temporal self-attention, per layer | 14.1 ms | 11.3 ms | 11.3 ms |
| encoder, 1 layer | 43.1 ms | 38.1 ms | 37.4 ms |
| encoder, 3 layers | 121.2 ms | 113.4 ms | 111.6 ms |

All pass; the default build (hand MSDA) is unchanged. The cross-attention's body is now ~1370 instruction packets per visible
(camera, query, head): 8 scalar chains of address and weight math, one per sampling point, each feeding its own gathers. The
hand kernel computes 32 points' addresses per vector instruction. Generated code needs a kernel with two vector axes (points for
the address math, channels for the taps), which the scheduler can't express yet. Splitting it into two kernels would write
~15-20 MB of per-point addresses and weights to DDR per layer.

**Generated MSDA: arithmetic sampling, and what vectorizing it would take.** The generated MSDA's sampling is now arithmetic only:
- floor by `+- 1.5 * 2^23` and a `max`/`min` step;
- corner validity as `max`/`min` products;
- the row index through the mantissa of `index + 2^23`.

Cross-attention went from 18.2 to 16.5 ms per layer. Generated-MSDA encoder: 37.4 -> 35.7 ms (1 layer), 111.6 -> 106.0 ms (3
layers), all pass. This needed a fix in tinygrad's simplifier: with float reassociation on, it folded `(t + c) - c` back to `t`.
Fused, it reordered `r - t` into `(R - t) - c` and lost `t`'s fraction at magnitude `2^23`. It no longer reassociates around a
float constant of `2^20` or more, which leaves the default models unchanged.

Tried and dropped: vectorizing the per-point address math. An output-axis upcast made the 8 heads x 8 points 64 lanes, and a
forward (SLP) vectorizer turned the per-lane scalar chains into vector ops (kernel 2998 -> 767 lines). But taking ~512
addresses and weights back out lane by lane per (query, camera) cost what the vector math saved (cross-attention 17.5 vs 16.5
ms). The upcast alone made the temporal attention 4x slower, and the result failed the output check on the phone (qf32
rounding). The hand kernel stages the values through a small table instead: vector stores, then scalar loads in the per-head
loop. Generated code would need two loop nests joined by a local buffer in one kernel, which tinygrad's scheduler can't express
yet. That is the missing piece for a generated MSDA at the hand kernel's speed.

**Hand MSDA kernel: tap tables.** The default build's MSDA (`HAND_MSDA=1`) got faster. The kernel builds each work item's tap
offsets and weights with HVX, then reads them back as scalars to address the value rows. In hexagon-sim timing mode, that
table-to-address chain was 43 of 89 cycles per point. Changes:
- **Two points per 64-bit table read.** The decoder's call went from 848 to 684 us.
- **One 2 x 2 window per point, kept inside the map.** The corners' weights shift with it at a border, so the table holds one
  row offset per point instead of four: 684 -> 587 us.
- **The next queries' offsets and weights L2-prefetched** inside the kernel: 587 -> 542 us. Putting them in VTCM instead was
  slightly faster for the call but displaced other buffers.

| model | before | now |
|---|---:|---:|
| decoder | 29.5 ms | 27.7 ms |
| encoder, 1 layer | 15.6 ms | 13.5 ms |
| encoder, 3 layers | 46.2 ms | 40.0 ms (SCA 12.9 -> 9.9, TSA 9.8 -> 6.8) |

All pass against onnxruntime. The kernel's own hexagon-sim checks pass for all eight case kinds (fp32 / uint8, multi-level).
Details and the dropped variants are in `scripts/android/msda_hvx/README.md`.

**Closing tinygrad's modeling gaps.** The hand kernels had relied on seven things the fork's tinygrad couldn't express. Each
was worked on in parallel on its own branch, then merged (fork commit `73f3ef25e`):
- **A staging buffer inside one kernel** (`Tensor.stage`). Two loop nests share a register table: vector code builds per-query
  tap rows and weights, and a scalar-indexed loop reads them back. This is the hand MSDA's structure. With it, the generated
  MSDA beats the hand kernel on the encoder. Cross-attention per layer: generated 16.5 -> 2.4 ms, hand 3.3 ms. Temporal
  attention: 11.3 -> 2.0 ms, hand 2.3 ms. MSDA now picks by query count: generated from 2048 queries (`MSDA_GEN_MIN_Q`), so
  the encoder's 2500 use it, and hand below that. The decoder's 900 stay hand: generated, the decoder was 25.3 vs 23.5 ms.
- **Multi-output kernels** (`MULTIOUT`). An elementwise consumer merges into its producer as an extra store. A LayerNorm or
  bias add now writes the fp16, row-padded HMX operand itself. That drops the separate cast and pad kernels: 1.3 ms in the
  decoder, about 3 ms in the 3-layer encoder.
- **Layout and residency as buffer attributes.** The HMX raw-tile layout is now `ParamArg.layout`; before, it was marked by
  an odd buffer size. Model code can request VTCM residency. The VTCM placer gets a refill pass that places regions it had
  passed over, and MSDA reads its inputs in place instead of copying them.
- **qf32 rules.** A qf32 subtract of nearly equal sf operands is not exact, so add-a-big-constant rounding tricks are unsafe in
  vectors. Vector int <-> float conversion, by contrast, is already exact integer code. On top of these rules:
  - a conversion-free LOG2;
  - an inline half -> float;
  - vectorization of strided transcendental kernels.

  The decoder's reference-point updates went from 1.15 to 0.27 ms.
- **A prefetch cost model.** Strided DDR streams get one l2fetch box per chunk of loop iterations, from a strip-mined loop.
  Contiguous vector streams keep their dcfetches, because boxes were slower for them. LayerNorm statistics went from 150 to
  49 us. The attention transposes went from 251 to 70 us: their cost was mostly a vector reciprocal per lane, now one
  reciprocal of the row.
- **fp16 weights.** GEMM weights are stored in fp16 instead of being cast on every run, and tiny-row pads use the hand row
  copy.
  - Overlapping HMX and HVX work is implemented, but behind `DSP_GRAPH_HMX_OVERLAP`, off by default. It is correct but saves
    nothing: moved calls held VTCM longer, and an in-kernel helper-thread queue cost more in fences than it parallelized.
- **Data-dependent work lists.** Measured, then dropped: the camera gate costs at most about 1.3 ms per layer, and a per-query
  work list gained nothing on real data. The generated MSDA's real cost was per-tap weights computed as qf32 vector chains
  over splats. `HVX_SPLAT_SCALAR` (off by default) keeps them scalar: 16.5 -> 8.7 ms per layer for the old generated
  cross-attention path.

| model | before | now |
|---|---:|---:|
| decoder | 27.7 ms | 23.5 ms |
| encoder, 1 layer | 13.5 ms | 9.7 ms |
| encoder, 3 layers | 40.0 ms | 29.6 ms |

All pass against onnxruntime.

**No hand kernels left.** Since fork commit `9edd28d9e`, every kernel in BEVFormer's three programs is generated. Two hand
kernels were still in use:
- **The decoder's MSDA (900 queries).** The generated MSDA kernel was already faster than the hand one, 2.9 vs 3.3 ms over six
  layers, but layers 1, 3 and 4 also ran two prep kernels each. Those layers' reference points are refined by a sigmoid of
  the previous layer's regression. The tables broadcast them over heads and taps, and that broadcast of computed values ends
  the scheduler's ranges. The tap columns and rows (`x0 + tap`, `y0 + tap`) were therefore realized as (Q, M, 4, P) int
  buffers by scalar kernels, 0.2-0.6 ms each. Storing the reference points first (a few KB) keeps the taps in the MSDA
  kernel's register tables. MSDA is now generated at any query count (`MSDA_GEN_MIN_Q=0`): decoder 23.5 -> 22.7 ms.
- **The row copy for the one-row can_bus MLP** (1 x 18 padded to 64 x 32). Padded both ways in one go, every lane was a
  scalar fp16 select, 94 vs 11 us. Columns first, then rows, gives one vector select per row instead.

| model | hand kernels in use | all generated |
|---|---:|---:|
| decoder | 23.5 ms | 22.7 ms |
| encoder, 1 layer | 9.7 ms | 9.8 ms |
| encoder, 3 layers | 29.6 ms | 29.5 ms |

All pass against onnxruntime. The hand kernels stay available behind `HAND_MSDA=1`, `HAND_ROWCOPY=1` and `HMX_ATTN=1|2`.
