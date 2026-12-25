# PLaMo 3 on the AMD XDNA2 NPU (Strix Halo)

`pfnet/plamo-3-translate-2b` translates on the Ryzen AI Max (Strix Halo) NPU, an AIE2P array of 8 columns x 4 cores,
with our own IRON (mlir-aie 1.4.3) designs and kernels; no Vitis AI / Ryzen AI runtime. Weights are int4 with one
scale per output row (the GPTQ codes of `hexagon-llm/common/plamo3_gptq.py --group 0`, the same the Intel NPU build
uses); activations are bf16 into the GEMVs, everything else fp32.

| file | what |
|---|---|
| `chain_design.py`, `kernels/chain.cc`, `kernels/attn.cc` | decode: one launch per layer runs attention (on 4 attention cores) -> o -> norm/residual -> gate_up -> SwiGLU -> down -> norm/residual -> the next layer's qkv (or the final norm and the LM head); the 25 launches of a token queue up front. In the same xclbin, the multi-row mode (prompt and prompt-lookup verification, 8 tokens a pass, one launch per matrix, glue on the host) |
| `rows_design.py`, `kernels/rows_chain.cc` | the fused multi-row chain: a layer's launch for 16 rows (prompt and draft-tree passes) or 32 (bulk), planned by `scripts/uopgen/targets/xdna_chain.rb` |
| `prefill_design.py`, `kernels/gemm_rows.cc` | the multi-row kernel in an xclbin of its own (its self-test) |
| `plamo3_chain.py` | the decoder: prompt passes, then the chain (or, with `--spec`, verify passes for prompt-lookup drafts); one KV cache the NPU and the host share (`--host-attn`: decode attention on the host) |
| `decoder_xdna.py` | Qwen3, Llama and Gemma 3 on the planned multi-row launches (int8), from a Hugging Face checkpoint or an ONNX file: `build`, `run`, `eval`; numbers in `docs/notes/uop-xdna-chain.md` |
| `hostops.c` | the host's share, built with gcc on first use and called through ctypes: the multi-row passes' attention, norms, bf16 staging, scales, residuals and SwiGLU |
| `gemv_design.py`, `kernels/gemv_i4.cc`, `plamo3_xdna.py` | the first version: one launch per GEMV, all glue on the host (`--host` runs the same math in NumPy) |
| `probe_stream.py`, `kernels/probe*.cc` | DDR -> core streaming bandwidth probe |
| `xdna_rt.py` | direct pyxrt runner: one xclbin/hardware context, several instruction streams |
| `nolock.c`, `env.sh` | environment (see below) |

`plamo3_reference.py` and `llm_reference.py` come from `../hexagon-llm/common`.

```sh
. ./env.sh
$PY plamo3_chain.py build BUILD/chain   # ~25 min: one xclbin, 11 instruction streams (first, mid, midf, last,
                                        # midh, lasth; rows_qkv, _o, _gu, _d rows_head, a sixth of the LM head);
                                        # mid, midf and last also get patch.npz (4 extra compiles each)
TOKENIZER_PYTHON=... $PY plamo3_chain.py run CKPT QDIR BUILD/chain [--spec | --medusa HEADS.npz] --text "..." --target en --check
```

`QDIR` holds `00.npz` .. `23.npz` (`{qkv,o,gu,d}_q` int8 codes in -8..7, `{..}_s` row scales) and `head.npz`
(`q`, `s`). `--check` runs the float32 reference over the prompt and the output and reports greedy agreement and the
logit error.

## Environment

- XRT 2.25 with the `amdxdna` plugin from Ryzen AI 1.8, the IRON venv `~/iron-1.4.3-py312-venv` (Python 3.12, which
  `pyxrt` needs).
- The XDNA shim maps a 64 MB device heap with `MAP_LOCKED`; under a desktop session's 8 MB `RLIMIT_MEMLOCK` opening
  the device fails with `mmap(...) failed (err=-11)`. Either raise the limit (`LimitMEMLOCK=infinity` for
  `user@.service`, or `prlimit --memlock=unlimited --pid ...`) or preload `nolock.so`, which drops `MAP_LOCKED` (the
  driver pins BO pages for DMA itself). `env.sh` does the latter when the limit is not unlimited.
- `xrt-smi examine` should list `NPU Strix Halo`, `aie2p`, `6x8`.

## Design

**Bandwidth.** Decode is bound by the weight stream. One shim stream per column, through the memtile and split to the
column's four cores, delivers 56.3 GB/s from DDR across the 8 columns for a 512 MiB stream (64 MiB: 50, the launch
cost included; 4 columns: 45; 2 KB-8 KB chunks and FIFO depths 2-3 are all the same). The int4 model is 1.32 GB a
token with the row scales (24 x 49.3 MB of layers, 140 MB of LM head), so the floor is 23.5 ms a token.

**GEMV kernel.** A core owns 16-row groups of the matrix and gets 16 rows x 512 k int4 chunks (+ 16 fp32 row scales in
the chain). Nibbles are stored as `u = code + 8`; `0x4300 | u` read as bf16 is `128 + u = 136 + code`, so unpacking is
two `unpack`s and one OR, and the -136 sum(x) correction is folded into the epilogue (fp32 accumulation keeps it
exact to ~1e-6). The inner loop is 6 cycles per 64 weights, about 3x what the DMA can feed.

**One xclbin, many shapes.** Core programs read their loop counts from a config object, so every matrix shape (and
every launch kind of the chain) is the same xclbin and differs only in the instruction stream (runtime sequence).
Switching xclbins costs ~1-2 ms; switching instruction streams costs nothing.

**Launches cost ~75 us each** (XRT submit + completion, measured with an empty kernel), whatever the drain size. The
first version (`plamo3_xdna.py`) made 97 a token: 4 GEMVs a layer and the head.

**The chain** moves the per-layer glue onto the cores: RMS norms, residual adds and SwiGLU are computed redundantly on
all 32 cores from vectors that go through an fp32 arena in DDR (cores emit 16-float row slices, joined per column;
the runtime sequence drains them and then broadcasts whole vectors back in 512-float pieces, so the cross-core
gathers cost a DDR round trip each, inside the launch). A token is 25 launches.
gate_up rows are packed so that each core gets matching gate and up groups and applies SwiGLU before emitting.

**The host side** (`hostops.c`) is the multi-row passes' glue (decode attention moved onto the NPU, below; with
`--host-attn` it is one C call a layer between launches): rows are normed, rounded and laid out for the kernel in one pass; SwiGLU's exp is a polynomial (max relative
error 2.3e-7, NumPy's float32 exp 2.0e-7) so that it vectorizes. Attention of a pass's rows (row j sees positions up
to pos0 + j) and SwiGLU can run their (row, head) / row loops on OpenMP threads (`HOSTOPS_THREADS`, default 1): at
load average ~20 four threads gained a few percent, but at ~55-65 they made the prompt 4x slower (2087 vs 528 ms) and
a decode step 3x (median 170 vs 54 ms), the team stalling at its barrier when a thread is descheduled. A decode
step's attention (one row, 16 heads) always runs on one thread.

**The prompt's last token** rides in the last multi-row pass, whose LM head (6 launches) gives its logits, instead of
a chain step that streams all 1.32 GB again: 21 ms off every prompt (45 tokens: 266 -> 246 ms; 21 tokens: 143 ->
121 ms, minimums of 10 alternated runs; the same argmax, logits within 2e-3).

**Prompt passes overlap.** A pass is a generator that stages a launch's input and yields it; the scheduler keeps
up to 8 passes in flight (`--streams`; each its own arenas), submitting each pass's next launch as soon as its host
work is done and waiting on the oldest. While the host works on one pass, the others' launches sit in the device's
queue, so neither the host glue nor the submit/complete round trip of each launch stalls the device. Pass k+1's
layer-i attention needs pass k's layer-i keys and values: the passes are served oldest first and a newer pass is
always behind, so they are written in time. Under load average ~55 (45 tokens, minimums of alternated runs): one
pass at a time 567 ms, 2 in flight 402, 4 339, 6 (all of this prompt) 263, against 205 ms with every launch queued
up front (no host work at all, the overlapped ideal at that moment).

**Attention on the NPU.** A decode step's attention runs on cores of their own, so the 25 launches of a token queue up
front with no host work between them. Fusing it into every core's program does not fit: the chain's control code is
8 KB, its kernels the rest of the 16 KB program memory, and attention adds ~8 KB. So columns 6 and 7 run 2 GEMV cores
(twice the rows each: the GEMV inner loop is ~4x faster than a core's share of the stream) and 2 attention cores,
one per KV head (6 query heads each). 3 GEMV cores a column would not divide a column's 320 rows into 16-row groups
(the column's output join needs equal counts), so every matrix splits evenly by column and then by the column's GEMV
cores: nothing is padded, and 3 cores a column still reach the full 56.3 GB/s (`probe_stream.py --cores 3`). The
GEMV cores read their loop counts from the config piece, so all of them compile to the same 16,288 bytes. In
multi-row passes the attention cores run the multi-row GEMM too, fed through DMA channels of their own (that kernel
has no headroom to give up a core).

- Launch k (0 = the first, k = layer k-1) gets a view of two 64 KiB-aligned blocks of one buffer: its own (gains,
  inputs, scratch) and the next, where it writes the next launch's residual and q/k/v, regrouped per KV head (the
  qkv rows are permuted at packing) next to the layer's q/k norm gains: each attention core's input is one 8 KB read.
- The KV cache is bf16 `[KV head][block of 16 positions][k, v][16 dim groups][16 positions][8 dims]` per layer (a
  block is 8 KB, the attention core's two FIFO objects), one buffer the host's prompt passes write too: a step
  streams blocks lo/16 .. p/16 as one linear read (a strided k/v pattern would need a 1024-long dimension; the shim's
  are 10 bits). The core puts this position's k and v into their slot of the last block in its own memory (so no
  separate pass for it) and writes them back to the cache.
- The cache read's offset and length and the k/v write's offset change every token. They are plain words of the
  instruction stream: the build compiles each patched kind (mid, midf, last) 4 more times with one parameter
  changed (first block, block count, last block, slot), keeps the words that differ and their coefficients, and
  checks that a combined change is predicted exactly; a step rewrites them (3 instruction buffers of ~3 KB). The
  kind's config piece (block count, valid slots, the rope table) comes from a per-token buffer.
- The first bf16 kernel (since replaced, below): q/k RMS norm and RoPE in fp32 (three-product multiplies); q scaled by log2(e)/sqrt(128) up front and
  rounded to bf16. AIE2P has no native bf16 matrix multiply (`aie::mmul` on bf16 is emulated with 32-lane
  elementwise MACs), so the scores are elementwise MACs laid out to need no reduction: a 32-lane k vector is 16
  positions x one dim pair, a q pair is broadcast as one 32-bit word, three heads' chains run interleaved, and a
  score is the even plus the odd lanes of its accumulator. The softmax keeps each head's max and partial sums in 16
  lanes (summed once after the last block); the max moves only when some score exceeds it by 8 (a plain vector
  compare: the lane reductions run only then, rarely). The exp is a 2^x polynomial without float <-> int
  conversions (those are emulated, with shift/saturate mode switches): x + 1.5 2^23 rounds, the integer part is read
  from the bits and clamped as an integer. p in bf16 against the bf16 v rows read straight from the FIFO object.
- Measured per 16 positions streamed from DDR on one core (config, then blocks, checked against NumPy; builds
  alternated in one process, `t_ab.py`-style, since the NPU clock moves minute to minute): the previous kernel (fp32
  cache, each (position, head) score a chain of 8 dependent MACs and a 5-level shuffle reduction, ~70 cycles) 8.9 us;
  the dim-pair layout with q and p split into bf16 hi + lo 2.05 us; the cheaper exp 1.94; p in bf16 1.68; q in bf16
  too **1.53 us**. Removing parts of the 2.05 us kernel: no compute at all 0.60 us (the 8 KB block's stream and the
  call; a depth-4 FIFO overlaps almost none of it: 0.05 us), no scores 1.55, no PV 1.41. The lo halves bought nothing
  the bf16 cache and bf16 output keep: attention against the host's grows from 2e-3 to 3.5e-3 (worst 7.8e-3), the
  logits stay within 1.7e-3 and `--check` is unchanged. (The 3.5 us an 8-position block quoted before came from a
  bench that never ran the config call, so its block header was garbage and the scores loop was skipped.) Scalar fp32
  is soft-float on the core, so all softmax bookkeeping is vector masks. One Peano trap: vector values live across a
  branch holding the rescale came out wrong, so the softmax runs as two passes, the rare rescale in memory first.
- An int8 cache would not pay. A core streams a FIFO from DDR at 12.4-13.5 GB/s whatever the object size (1-16 KB,
  `fa/t_kvstream.py`-style probe: no per-object cost), and the stream overlaps compute: the kernel on one cached
  block pair, nothing streaming, takes 1.25-1.27 us a block against 1.52-1.58 us streamed, so only ~0.29 us of the
  8 KB block shows (a depth-4 FIFO: 0.04 us of it; it is the DMA's writes slowing the core, as with a synthetic
  kernel: +0.17 us). Halving the bytes would save at most ~0.15 us of a 1.55 us block, less than an int8 -> bf16
  dequantisation costs here (int <-> float conversions are emulated; only 7-bit codes convert for free, as the GEMV's
  nibbles do). Long contexts are bound by the kernel's compute: 1.26 us is ~2.3 k cycles for 768 32-lane MACs (6
  heads x (64 score + 64 PV)), about 3x the MAC count.
- Profiled with a core trace of the block bench (one core routes; `event0()`/`event1()` between the phases), a
  block was: scores 594 cycles, rescale check 152, 2^x 331, PV 655, and 614 between blocks, 506 of them waiting for
  the next block: the FIFO had 3 buffers (IRON sizes a consumer at its largest acquire + 1, whatever the depth), so
  only half of the next k, v pair streamed in during a block. `af.cons(depth=4)`: 133 between blocks. And the
  scores loop spent its cycles on address arithmetic and scalar q-pair loads for `vbcst`: the q pairs are now
  broadcast once a step (the first block) into the attention core's `xin` (heads 0-4; it holds the multi-row
  accumulators otherwise) and a 4 KB buffer (head 5), and the loop is two heads, four chains (even and odd dim pairs;
  six accumulators spill), vector loads only, at the MAC rate. A block 1.58 -> 1.24 us (bench), errors unchanged.
  Decode: position 1000 27.2 -> 26.4 ms, 3000 30.0 -> 28.3 ms (attention's share at 3000 ~5.1 -> ~3.5 ms); `t_att`
  3.5e-3 (worst 7.8e-3), `--check` the same. What is left is near its bounds: PV's MACs each need a p broadcast in the
  same vector slot (~40 cycles a 32 MACs), and the 2^x Horner chains are latency- and register-bound.
- **bfp16 matrix products** replaced those elementwise MACs. AIE2P has no native bf16 matrix multiply, but it has one
  for bfp16 (8 values share an exponent, 8-bit mantissas): `mac_8x8_8x8T` does 512 MACs an instruction against 32. The
  second operand is taken transposed, so 8 positions x 8 dims of k as they lie in the cache are an operand, the scores
  come out as [8 heads][8 positions], and that is the softmax's 64-lane vector and the P operand of the v sum as it is
  (v is transposed on the core). bf16 converts to bfp16 through an accumulator. hi alone costs accuracy (each of q, k, p
  and v adds ~6e-3; 2e-2 on the block bench against 3e-3), so each operand is hi + lo (lo = what h x identity leaves)
  and a product is hi hi + lo hi + hi lo: 2.6e-3 to 3.1e-3, as before. The softmax runs on 64 lanes (the bf16 MAC is 64
  wide on `dm` accumulators, not 32). A block, builds alternated: 1.09 -> 0.73 us with the NPU clock up. Decode (old and
  new alternated, minimum of 8 x 20 steps): position 45 24.73 -> 24.68 ms, 1000 26.04 -> 25.57, 3000 28.16 -> 27.11;
  `--check` the same (11/11 at 0.141, 43/44 at 0.187). What is left of a block (~1300 cycles by a static count): scores
  ~200, two 2^x ~250, converting v ~270, the v sum ~190; the 8 KB stream alone is ~0.6 us. Peano traps: a loop that
  derives its address from the counter (`p + g * 128`) does not pipeline, bumped pointers do; a loop that picks one of
  two accumulators by its index gave wrong sums; converting v and summing in one loop runs out of accumulators.
- Writing the buffer descriptors of a gather's fills before the wait for its drains (only the queue pushes left after
  it) gains almost nothing: 918.7 vs 919.7 us a mid launch, the instruction streams alternated in one process. The gathers wait for the slowest
  column, not for the controller.
- **Do not run two processes on the NPU at once.** With another process's launches in between, a decode step's logits
  come out wrong (off by 10-40, no error reported); most likely the residual that the GEMV cores keep in `h1` from one
  launch to the next does not survive a hardware context switch. Accuracy checks and benches must hold the device alone.
- The host's attention (`--host-attn`, and the multi-row passes) reads the same bf16 cache: per (row, KV head) it
  takes the 6 query heads together, block by block, converting each v row once: 0.6-0.8 ms a layer for 8 rows at
  position 500 against 3.2-4.2 ms for the fp32 per-head loop before.

Decode ms/token by position: this build with NPU and with host attention (`--host-attn`), alternated in one
process; the dim-pair build before the kernel's cheaper exp and bf16-only q/p (`dim-pair, hi+lo`) the same way right
after it (load average 13-15, best of 2 x 24 tokens); and the build before that (fp32 cache, the per-head kernel),
measured earlier at load average 130-145:

| position | NPU attention | host attention | dim-pair, hi+lo: NPU | fp32 cache: NPU | fp32 cache: host |
|---|---|---|---|---|---|
| 45 | **25.3 ms** | 27.4 ms | 25.5 ms | 25.8 ms | 28.5 ms |
| 200 | **25.6 ms** | 28.5 ms | 25.8 ms | 28.1 ms | 32.8 ms |
| 1000 | **27.3 ms** | 37.1 ms | 28.3 ms | 39.6 ms | 51.9 ms |
| 3000 | **30.2 ms** | 48.2 ms | 31.9 ms | 56.5 ms | 84.9 ms |

(The host attention column at 3000 is the dim-pair run's: this build's own read 67.8 ms, the host's code is the same.)
A cached position now costs ~1.7 us a token (~10 us with the fp32 cache). The attention outputs agree with the
host's within 3.5e-3 (worst 7.8e-3), the logits within 2e-3 (the same argmax); `--check` is unchanged (11/11 at 0.140, 43/44 at 0.187, also
with `--spec`).

**Glue math.** The norms, residual updates and SwiGLU run on every core between the GEMVs, and the weight stream
waits for them. A mid-layer launch with that math removed but the same data movement was 78 us faster (0.948 vs
1.026 ms) and within 11 us of the GEMVs alone: the cross-core gathers themselves are cheap. `aie::mul` on fp32
vectors spends nine bf16 products, and the loops were latency-bound at 11 cycles an element for the residual update.
`chain.cc` now splits each fp32 operand into bf16 hi + lo and keeps three products (a_hi b_hi + a_hi b_lo + a_lo b_hi,
relative error < 2^-16), 32 lanes an iteration: 1.9 cycles an element for the residual update, 0.7 for the
norm-to-bf16, 0.34 for the sums of squares, and SiLU half its cycles. Deeper weight FIFOs to ride out the glue do not
build: past depth 2 the core's FIFO bookkeeping is unrolled past program memory.

**One xclbin for both modes.** A different xclbin is a different hardware context, and switching costs ~4 ms each way
(the first chain launch after a pass on a separate multi-row xclbin took 4.2-5.2 ms, against 0.3 ms on the merged
one), twice per prompt-lookup verify pass. The chain's core program therefore also runs the multi-row GEMM: the config
piece picks the mode, x arrives in the chain's 2 KB pieces, the multi-row chunks are padded to the chain's 4160 B, and
the accumulators reuse the GEMV input buffer. With the shared rsqrt and the embedding load folded into the
sum-of-squares kernel it fits: 15,968 of the 16,384 bytes of program memory.

**Multi-row passes** run 8 tokens against each weight chunk. The weights stream K-slice major (`[kc][group][core]`)
with x broadcast one 512-wide slice at a time, so a core keeps all its groups' accumulators (at most 40 groups x 16
rows x 8 tokens) and the down projection (K = 10240) fits in one launch. In the kernel the 32 vector lanes are 16 rows
x 2 k: one unpacked weight vector is multiplied with each token's x pair broadcast over the lanes (a 32-bit
broadcast), 4 tokens at a time (AIE2P has five accumulator registers; more spill), and the two k phases are folded once
a slice. The first version unpacked a row's 32 nibbles against 4 tokens and reduced each row with a shuffle tree after
every 512 k, which cost as much as the MACs: the lanes-as-rows kernel is ~1.4x faster and runs at the DMA rate for 4
and 8 tokens alike (gate_up 0.55 ms, down 0.32 ms with the NPU clock up, vs 0.79 and 0.44).

**Prompt lookup** (`--spec`, the Intel build's trick). After each token, the last 3 (or 2) tokens are looked up in
the prompt and the output so far; if they occurred before, the up to 7 tokens that followed are a draft, and one
8-row pass (the prompt-pass machinery plus the LM head in 6 launches) checks the current token and the draft
together: the leading draft tokens that match the greedy choices are kept, plus the next greedy token. Without a draft
the decoder takes an ordinary chain step, so prose (which rarely repeats a 2-gram) loses little. Since the multi-row
kernel is bandwidth-bound, 8 rows cost the same as 4. The output is the same token sequence as plain greedy
decoding.

**The fused multi-row chain** (`rows_design.py`, `kernels/rows_chain.cc`; kinds rfirst, rmid, rlast, and the same for 32
rows in `rows32/`). One launch a layer for 16 or 32 rows, as the decode chain does for one: 25 launches a pass, and only
the attention is left to the host. A core cannot hold 16 rows' vectors (the residual stream alone is 160 KB), so each
keeps its own 80 elements of it; an rms needs every core's sum of squares, and the 32 cores' sums for 16 rows are one
broadcast piece through DDR. The accumulators must fit too: gate_up runs in 2 parts and the LM head in 10, each with the
input broadcast again; for 32 rows 4 and 21, and the weight chunks are 256 columns wide instead of 512, or the input
slice alone would take 37 KB. The residual stream is loaded and stored by every launch, so passes can interleave. The
GEMM is bfp16 (`mac_8x8_8x8T`): the int4 codes go in as mantissas (`insert`, exact), the inputs as a hi + lo pair. A
launch is within 1.7e-3 of float64 math with bf16 GEMM inputs, and a row's result is the same bits with 16 and 32 rows.
Going back and forth between this xclbin and the one-row chain's costs ~3.6 ms.

These sizes, the DDR transfers and the weights' order come from `scripts/uopgen/targets/xdna_chain.rb` (`build` runs it, so
it needs Ruby), which plans any list of matmul, residual, norm and element-wise ops (`xdna_map.rb` makes the kernels of the last); the plan is `plan.json` beside the kinds,
read again at run time. The cores run the launch's op table, so their program does not depend on the layer.
`docs/notes/uop-xdna-chain.md` has the ops and limits.

A mid-layer launch is 1.1 ms for 16 rows and 1.3 ms for 32; 0.93 ms of it is the weight stream (measured with every
kernel stubbed out), so more rows a pass is what pays. SwiGLU's kernel was the largest of the rest (~0.3 ms for 32 rows):
it now works on 64 lanes a call with a shorter exp, which halves it. Program memory is the tight part (16 KB): a
core's vectors are one buffer, since a kernel used on two is linked twice.
`build` clears a kind's directory first: IRON keeps the kernels' old objects when only their source changed.

**Bulk** (`plamo3_chain.py bulk CKPT QDIR BUILD/chain IN OUT --target en`: a file's lines). A pass's 32 rows are of any
texts: one for each text that decodes, the rest for prompts; a finished text's slot goes to the next one. Two passes
overlap, one's attention on the host during the other's launch. 126 texts, idle GPU, alternated:

| rows a pass | output tokens/s | ms a pass | rows used |
|---|---|---|---|
| 16 | 213, 214 | 28 | 85% |
| 32 | 288, 292 | 35 | 71% |

The outputs are the same as one text at a time's. Short files do not fill the rows: 25 lines run at 160 tokens/s. This is
with 4 attention threads, `bulk`'s default; they share out the texts (`attn_texts`).

**Draft trees** (`--medusa HEADS.npz`, the heads of `npu-zenpu/plamo3/medusa_train.py`; the first two). With the fused
kinds in the build, every decode pass checks a tree of the next token and 7 drafts (`TREE_ROWS`; 15 are no better, and
32-row launches are 15-20% slower here), and the one-row chain (and its copy of the weights) is not loaded. The drafts are made on the host from the pass's final hidden state (`draft()`, int4 with
VNNI, ~1 ms on 8 threads): the likeliest nodes by the product of the two heads' probabilities. Drafts only come from the
32768 most frequent output tokens, which `plamo3_chain.py shortlist HEADS.npz OUT.npz GEN.jsonl..` adds to the heads
file. A row attends to its ancestors only, and the kept rows' keys and values move into place (`move_kv`).

Four texts, 46-48 tokens each, alternated with plain decoding in one process (best of 3; `HOSTOPS_THREADS=4`), idle GPU.
This is the first, 8-row version of the fused chain; the 16-row one took 19.5-21.8 on a loaded host:

| text | plain ms/token | `--medusa` | tokens a pass |
|---|---|---|---|
| GPL, en->ja | 24.9 | 20.6 | 1.55 |
| weather, ja->en | 24.9 | 19.3 | 1.64 |
| science news, en->ja | 24.9 | 19.6 | 1.62 |
| an essay, ja->en | 25.0 | 18.1 | 1.74 |

With the GPU ~98% busy, which slows the weight stream, it was 29.5-35.9 against 24.1-31.0.

The tokens are plain decoding's in all four, and `--check` gives the same 11 of 11 and 43 of 44 (error 0.141, 0.186).
Before the fused chain, the 102-launch passes cost ~1.5-1.65 steps and trees gained nothing, also
when run only where the drafts looked good.

`hostops.c` is AVX-512 now. Against the version before, with the device's output cold in the cache: SwiGLU 241 -> 81 us for 8
rows, attention at position 1000 1.3-1.7 -> 0.5 ms for 4 rows, the others 1.2-1.9x, with the same bits in the staged
inputs.

## Precision traps found on AIE2P

- **The core's default rounding mode is floor.** fp32 -> bf16 conversions on the cores (`accum::to_vector<bfloat16>`)
  rounded every GEMV input toward -inf: the chain's outputs were 2e-3 off a bf16 GEMV with the same inputs, and the
  en->ja sentence below came out 18 of 22 instead of 19 of 20. The converting kernels now call
  `aie::set_rounding(aie::rounding_mode::conv_even)`; the chain then matches NumPy bf16 math to 3e-6. (Found by
  feeding exactly representable inputs, +-1 with unit gains, and recovering the device's GEMV input by least squares:
  it was 0.996 for +1 and 1.0 for -1.)
- **The rounding mode outlives a launch**, and kernels that ran before a program's first `set_rounding` used floor: the
  first run's logits were ~5e-3 off every later one's. The config kernels set it now. Also, the attention's bfp16 v
  blocks share an exponent over 8 positions, so stale cache slots after the current one (dropped drafts) changed the
  rounding of valid ones; the core clears them. Prompt passes, steps and multi-row passes now repeat bit for bit (0 of
  572 results differ; before, nearly all did).
- `aie::mmul<8, 8, 4, bfloat16, bfloat16>` and `<4, 8, 4>` are emulated with broadcast MACs (Peano); plain 32-lane
  bf16 MACs were 2-3x faster for 4 and 8 tokens.
- The NPU clock moves on its own (power mode `default`; `xrt-smi configure --pmode` needs root, and the per-context QoS
  hint `gops` changed nothing): the same 8-row launch measured 1.2 ms in one minute and 0.85 ms in the next, so
  kernels are compared alternately in one process.
- `aie::tanh` and `aie::exp2` return bf16: a SwiGLU built on them is ~0.5% off per element. `chain.cc` computes exp
  in fp32 (range reduction + a degree-8 polynomial) and refines `aie::inv` with Newton steps; it costs nothing
  measurable (the mid launch is the same 1.59 ms either way under the same load).
- `aie::invsqrt` is an approximation; `chain.cc` adds two Newton steps (it did not change the outputs measured here).
- fp32 elementwise multiplies are emulated through bf16 products (`aie::mul`: nine of them, fp32-accurate; the
  residual update matched NumPy to 1e-7). `chain.cc` now uses three (relative error < 2^-16); the `--check` tokens and
  logit errors are unchanged (11/11 0.140, 21/22 0.168, 43/44 0.187).

## Measured

The host is shared with other jobs that load DRAM (load average 10-45 during these runs), and that moves every
number here by tens of percent: the same mid-layer launch took 1.03 ms (48 GB/s) at one moment and 1.59 ms (31 GB/s)
at another. Comparisons below are runs alternated back to back; absolute numbers are the best seen.

Decode, ms per generated token (the 11-token sentence, 10 steps):

| version | launches a token | ms/token | NPU part |
|---|---|---|---|
| a GEMV per launch, glue on the host (`plamo3_xdna.py`) | 97 | 40.3 best; 61-65 when alternated with the chain | 33.7 |
| chain (`plamo3_chain.py`) | 25 | 30.1 on a quiet host (load 4); 32-52 when alternated under load | 27.6 |

In isolation (one launch repeated, quiet moment): first (embedding -> qkv) 0.19 ms, mid 1.03 ms (49 MB, 48 GB/s),
last (with the 140 MB head) 3.38 ms (54 GB/s): 27.3 ms of NPU a token against the 23.5 ms streaming floor. The host
part (attention over the cache, launch setup) was ~2.5 ms on a quiet host with NumPy attention. Alternated in one
process under load average ~100, the host time of a step (everything but the launches) is 1.67 ms with `hostops.c`
and per-layer arenas against 4.21 ms before (best of 8; medians 1.77 and 5.18); the C attention of one layer at
position 25 takes 27 us there. The tokens are the same and the logits within 7.5e-3 (a different fp32 summation
order).

Prompt (8 tokens a pass, the 45-token paragraph): 0.42 s, 9.2 ms a token on a quiet host (one token a pass through
the chain: ~40 ms a token under load). In isolation the lanes-as-rows kernel makes an 8-token layer pass 1.21 ms
(0.151 ms per token-layer) against 1.65 for the first kernel; end to end under load average ~30 the two are within
noise (793 vs 826 ms for 44 tokens), the host glue between launches being the rest. Moving that glue to `hostops.c`
halves the prompt: 74 tokens in 751 ms against 1195 ms with the NumPy glue (best of 6, alternated in one process under
load average ~45-75; medians 813 and 1548), the same argmax and logits within 2.3e-3.

Prompt lookup, alternated with plain decoding in one process (best of 3; `bench.py --spec` for one text); the
outputs are identical. With NumPy glue, under load average ~25-30 (plain decoding ~47 ms/token there, 30 on a quiet
host), and with `hostops.c`, under load average ~65-80:

| text | tokens | tokens a pass | plain | `--spec` | plain, `hostops.c` | `--spec`, `hostops.c` |
|---|---|---|---|---|---|---|
| en->ja technical instructions (commands, flags, names) | 120 | 2.07 | 48.6 ms/token | 36.5 | 54.0 | 38.9 |
| ja->en spec list (model names, numbers) | 88 | 1.69 | 47.7 | 37.8 | 47.7 | 36.9 |
| ja->en weather paragraph (prose) | 44 | 1.02 | 46.9 | 48.2 | 55.0 | 54.4 |
| en->ja GPL notice | 81 | 1.04 | 47.6 | 49.2 | 57.0 | 56.2 |

A verify pass is 102 launches (4 a layer and 6 for the head) against the chain's 25. With the NumPy glue it cost
about 1.6 plain steps and prose lost ~3% on missed drafts; with `hostops.c` the misses no longer cost anything
measurable.

The bench (`bench.py`, 6 runs): on a quiet host (load average 4) prompt 416 ms for 45 tokens (9.2 ms a token), decode
30.1 ms/token (NPU 27.6), all six runs within 2%; under load average ~40, 639 ms and 41.1 ms/token (NPU 37.4).

With the three-product glue and the merged xclbin, load average ~20-28: prompt 257 ms for 45 tokens (5.7 ms a
token), decode **26.5 ms/token (NPU 25.6, host 0.9)**, all six runs within 2%. With the last prompt token in the last
pass and the threaded host glue: prompt 214-236 ms (**4.8-5.2 ms a token**; the NPU clock drifted during those runs).
An 8-token pass then takes ~40 ms: ~31 ms in its 96 launches (21 ms of weight stream at 56.3 GB/s, the rest launch
cost) and ~9 ms of host work between them, which the launches wait for (now overlapped, above). Prompt lookup there
(best of 4):

| text | plain | `--spec` |
|---|---|---|
| en->ja technical instructions | 27.4 ms/token | 20.0 |
| ja->en spec list | 31.1 | 23.2 |
| ja->en weather paragraph | 26.5 | 27.5 |

A chain step and a verify pass take 70.3 ms together on the merged xclbin against 73.5 ms with the separate one
(minimums of 75; medians 81.3 and 86.7).

### Against the ideal

The 45-token paragraph. The ideal is the weight stream at the 56.3 GB/s the NPU's shim DMA reaches
(`probe_stream.py --nchunks 4096`); compute is not the limit in decode (the GEMV inner loop runs ~3x faster than the
DMA feeds it). The first rows were measured on a quiet host before the C host side, the faster glue and the merged
xclbin; the others under load average ~20-28 with all three.

| | ideal | measured | of ideal |
|---|---|---|---|
| decode, end to end, attention on the NPU (load ~10-30, 45-token paragraph) | 23.5 ms | **25.8 ms** (host attention 27.7-28.2) | 91% |
| prompt, end to end, passes overlapped (same runs) | 2.6 ms a token | **3.3 ms a token** (150 ms) | 79% |
| decode, NPU part (25 launches), host attention | 23.5 ms (1.32 GB at 56.3 GB/s) | 25.6 ms | 92% |
| decode, end to end, host attention | 23.5 ms | 26.5 ms | 89% |
| prompt, end to end, one pass at a time | 2.6 ms a token | 4.8-5.2 ms a token | 50-54% |
| decode, NPU part (25 launches), before | 23.5 ms (1.32 GB at 56.3 GB/s) | 27.6 ms | 85% |
| decode, end to end, before | 23.5 ms | 30.1 ms | 78% |
| decode, mid launch (49.3 MB) | 0.875 ms | ~1.04 ms in the loop | 84% |
| decode, last launch (layer + head, 184 MB) | 3.26 ms | 3.38 ms | 97% |
| prompt, NPU part (8 tokens a pass) | 2.6 ms a token (layers only) | 7.3 ms a token (2.43 ms a layer pass); lanes-as-rows kernel in isolation, clock up: 3.6 ms (1.21) | 36%; 72% |
| prompt, end to end, before | 2.6 ms a token | 9.2 ms a token | 28% |

**The overlapped ideal**: the same launches with the host work removed, one after another (submit, wait, sync), and
all queued up front (the device's own time), in one process at one moment (load average ~55: the host's jobs also
slow the NPU's DDR stream, so all three columns are above the quiet-host numbers; minimums of 18):

| | real | launches only, one at a time | launches queued |
|---|---|---|---|
| decode step (25 launches) | 46.8 ms | 43.8 ms | 34.4 ms |
| prompt, 45 tokens (6 passes, 582 launches) | 263 ms (6 passes in flight) | 346 ms | 205 ms |
| decode step, load ~12-20 | 25.9 ms | 25.1 ms | 24.1 ms (floor 23.5) |
| prompt, 45 tokens, load ~12-20 | **161 ms, 3.6 ms a token** (2 in flight: 198) | 185 ms | 146 ms |

The prompt now runs within 1.3x of its queued time, and faster than its launches one at a time: the host work and
the round trips hide behind the device. A decode step cannot queue: each launch needs the attention the host computes
from the previous one, so the round trip of each of its 25 launches (~0.4 ms here, ~0.1 ms on a quiet host) stays.
What remains between the queued prompt and the 2.6 ms a token of weight stream is the device's own cost per launch:
205 ms is 4.6 ms a token, 96 launches a pass.

**Where decode's last 1.6 ms goes now** (position 40, load ~10-40, launch kinds queued back to back in one process):
the host's share of a step is ~0.2 ms (patching, syncs, logits, argmax; submitting the 25 launches 0.17 ms, behind
the device), and the 25 queued launches take 24.8-24.9 ms. Fitting queued time against weight bytes (mid 49.3 MB 931
us, last 184 MB 3294 us, first 5.3 MB 120 us) gives 56.9 GB/s and 23.2 ms of pure stream a token; a mid launch spends
~66 us beyond its stream: ~18 us is attention (mid vs midh at this position), ~26 us what even the first launch
carries, the rest the three in-launch gathers. **A whole step in one launch does not help**: an instruction stream
running the first launch and all 24 layers back to back (312 KB, the cache parameters patched for local and full
layers, every layer's weight stream queued one layer ahead; the core programs unchanged) gave bit-identical logits
and the same time (25.06 vs 25.12 ms at position 45, 27.77 vs 27.65 at 1000). The launch boundaries cost the device
next to nothing. **Nor does deeper weight buffering**: memtile objects of 5 chunks a core (`consumer_obj_type`: the
memtile side sends them on to the core one 4160 B chunk at a time, so neither the BD count (a memtile's even channels
share 24 BD IDs and are full: a plain depth 3 does not build) nor the cores change; the stream packed in 5-step
groups) buffer up to 12 chunks a core instead of 4, ~28 us of the whole stream, and change nothing: 24 queued mid
launches 931.6 vs 930.4 us each, the step 24.88 vs 24.79 ms, `--check` the same. So the weight stream is not held
up behind attention and the gathers in a way a buffer absorbs; what the ~66 us are (the cores' own pace on the
2-GEMV-core columns after a stall, the instruction stream's processing, the head and tail of a launch) would take a
trace to tell.

**What an AIE trace shows.** IRON's `Program.enable_trace` works on this design only for memtiles and shims: a core
tile's trace has no way down, as the 4 south links of every column's core row carry its 4 cores' outputs (circuit
flows), so even one traced core gives "Unable to find a legal routing". Tracing column 0's memtile (weights-in port
running / stalled, the port to core (0,2)) and shim (DMA tasks, memory starvation, stream backpressure) over a whole
queued step, ~1.75 GHz timer: in a mid launch the shim's weight DMA waits on DDR ~49% of the time and the stream runs
~47% (column 6, 2 GEMV cores and the attention cores: 46%, the same), so the columns share the NPU's ~57 GB/s and no
column is starved by its cores. The rest, ~4.8% (78 k cycles, ~45 us), is backpressure in four long episodes, one at
each gather of the layer: after attention 28 k cycles, after o 18 k, after gate_up 13 k, after down 18 k (a launch
boundary only ~3.4 k). In each, core (0,2) has finished its rows and its small buffer fills; the next group starts only
when every column's drain is done (`g.finish()`), then the fills, the vector's DDR round trip and the norms. With the
5-chunk memtile objects the trace says why they gave nothing: the attention stall drops to 7 k, but the others stay
(18, 14, 18 k), as column 0 now finishes its rows earlier, fills its bigger buffer earlier and waits just as long for
the slowest column and the round trip, while a launch's first 83 KB object adds 8 k cycles at its start. What is left
at short contexts is these four synchronisations a layer, not the stream or the cores' pace.

Tracing shims 0-5 as well (the drains, and shim 3's vector fills) splits a gather (o -> gate_up, cycles from the
launch's start): columns 0-3's drains done at 160-161 k, core (0,2) idle from 166 k, the controller starts the fills at
174.5 k (shims 4-5's timers decode several k cycles off, so the last column's drain is not placed), the 25 pieces end at
188.2 k, weights flow again at ~191 k. So ~9 k cycles of waiting for the slowest column and the controller, then
~14 k of fill. The fill runs at the cores' pace, not the stream's: every GEMV core works through the whole 2560-wide
sum of squares, residual and norm (~12 k cycles). Sending fewer bytes therefore does not help: the residual h in each
gather's [o, h, gain] triple is what every core already holds (`h1`: the previous launch leaves it there, and the
gathers' h is h1 drained), so the gathers now send pairs of 256 o and their 256 gains (10 pieces fewer a mid launch,
logit errors unchanged, the core program 256 B smaller) and a mid launch takes 928.5-928.9 us vs 928.9-931.7 us,
within noise. A trap on the way: with only one-piece acquires IRON gives the cores' vin FIFO 2 buffers, choosing
between 2 is a select, and LLVM then unrolls every piece loop of the core program (+2.7 KB, it no longer links);
`vin.cons(depth=4)` keeps the 4-way lookup and the loops.

Nor are the 2-GEMV-core columns what the gathers wait for, though their cores are ~91% busy (740 chunks a mid launch
against 370 in the other columns). Giving every core about the same work (o and down 6 vs 4 groups, gate_up 46 vs
44: 426 vs 404 chunks; the 4-core columns stream 15% more bytes) keeps `--check` the same and makes a mid launch
slower, 941.5 vs 928.6-930.5 us: the launch follows the NPU's total DDR bandwidth (+1.4%, not the +15% of a fixed
per-column rate), and the waits did not shrink.

What does shorten a gather is the cores' own work in it: the residual update ran 60 cycles a 32-lane step, latency-bound;
two independent 32-lane chains an iteration take 64 cycles for 64 (+160 B of program), and a mid launch drops
from 930.2-930.6 to 928.0-928.1 us (step 24.84 -> 24.77 ms), `--check` the same. Likewise the sum of squares (two
accumulators) and the fp32 -> bf16 load of the SwiGLU output (32 lanes a step, 6 cycles for 32 instead of 10 for 16):
924.4-924.6 us (step 24.64-24.68 ms). The GEMV core program is now 16,256 of 16,384 B.

Before attention moved onto the NPU, what was left of decode's 3 ms: 25 launches at ~75-90 us each, of which
submitting is 15-35 us and the rest completion (polling the run state instead of a blocking wait changes nothing:
107 vs 105 us for an empty launch), ~2 ms; the host's attention and syncs ~0.9 ms. Queued, the launches' round trips
are gone; attention then cost the device ~14 us a cached position a token, ~1.7 us since the bf16 cache and the
kernel rework above.

Where the 6.6 ms of decode went before (quiet host, before `hostops.c`): 25 launches x ~75 us of submit/complete is 1.9 ms;
the in-launch DDR round trips of the cross-core gathers (3 a layer) and pipeline fill ~2.2 ms; host attention, the KV
cache and launch setup ~2.5 ms, which `hostops.c` cuts by about 60% (above; not yet measured on a quiet host). Submitting costs
15-35 us whatever the size of the weight BO (5 to 184 MB); the rest of the ~75 us is completion. The whole SoC's
LPDDR5X-8000 x 256-bit (256 GB/s) would allow 5.2 ms a token, but the NPU's DMA reaches about a fifth of that, and
that is the bound we measure against.

The first prompt kernel was compute-bound: its 8-token passes streamed weights at 15-22 GB/s, the per-row shuffle-tree
reductions costing as much as the MACs. The lanes-as-rows kernel (above) streams at the DMA rate; what remains is the
4 launches a layer and the host glue between them (norms, attention, RoPE for 8 rows), ~1.9 ms a token before
`hostops.c`.

For comparison, the same int4 codes on the Intel NPU (PR #2391) decode at 34-39 ms/token, and the Hexagon V68 build
(`hexagon-llm`, Q8B) at 153 ms/token.

Against the float32 reference (`--check`, teacher-forced on our tokens), with the chain and the 8-token prompt passes (the first kernel). With the lanes-as-rows kernel (a different fp32 summation order) the sentence is 11 of 11 again,
the en->ja sentence flips a near tie and comes out NPUがデコーダ層を処理する間、ホストは… (21 of 22, error 0.167), and
en->ja technical instructions are 119 of 120 (0.136); `--spec` gives the same tokens as plain decoding:

| input | output | reference greedy = NPU | logit error, median (worst) |
|---|---|---|---|
| 会議は来週の月曜日に変更されました。 | The meeting has been rescheduled for next Monday. | 11 of 11 | 0.141 (0.247) |
| an English sentence (en->ja) | NPUがデコーダ層を処理し、ホストがキーバリューキャッシュと埋め込みテーブルを保持する。 | 19 of 20 | 0.189 (0.657) |
| a three-sentence Japanese weather paragraph | 44 tokens, a faithful translation | 43 of 44 | 0.186 (0.286) |

The same int4 math in NumPy (`plamo3_xdna.py --host`) gives the same tokens and errors; the misses are the int4
weights' (the Intel NPU build with the same codes: 11 of 11 and 19 of 20 on the first two).

