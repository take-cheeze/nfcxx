# PLaMo 3 on the AMD XDNA2 NPU (Strix Halo)

`pfnet/plamo-3-translate-2b` translates on the Ryzen AI Max (Strix Halo) NPU, an AIE2P array of 8 columns x 4 cores,
with our own IRON (mlir-aie 1.4.3) designs and kernels; no Vitis AI / Ryzen AI runtime. Weights are int4 with one
scale per output row (the GPTQ codes of `hexagon-llm/common/plamo3_gptq.py --group 0`, the same the Intel NPU build
uses); activations are bf16 into the GEMVs, everything else fp32.

| file | what |
|---|---|
| `chain_design.py`, `kernels/chain.cc` | decode: one launch per layer runs o -> norm/residual -> gate_up -> SwiGLU -> down -> norm/residual -> the next layer's qkv (or the final norm and the LM head) |
| `prefill8_design.py`, `kernels/gemm8.cc` | prompt: 8 tokens a pass, one launch per matrix, glue on the host |
| `plamo3_chain.py` | the decoder: prompt passes, then the chain; attention and the KV cache stay on the host |
| `gemv_design.py`, `kernels/gemv_i4.cc`, `plamo3_xdna.py` | the first version: one launch per GEMV, all glue on the host (`--host` runs the same math in NumPy) |
| `probe_stream.py`, `kernels/probe*.cc` | DDR -> core streaming bandwidth probe |
| `xdna_rt.py` | direct pyxrt runner: one xclbin/hardware context, several instruction streams |
| `nolock.c`, `env.sh` | environment (see below) |

`plamo3_reference.py` and `llm_reference.py` come from `../hexagon-llm/common`.

```sh
. ./env.sh
$PY plamo3_chain.py build BUILD/chain          # ~1 min: 3 instruction streams (first, mid, last), one xclbin
$PY prefill8_design.py BUILD/prefill8          # ~20 s: 4 instruction streams (qkv, o, gate_up, down)
TOKENIZER_PYTHON=... $PY plamo3_chain.py run CKPT QDIR BUILD/chain --prefill BUILD/prefill8 --text "..." --target en --check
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
gathers cost a DDR round trip each, inside the launch). Only attention runs on the host, so a token is 25 launches.
gate_up rows are packed so that each core gets matching gate and up groups and applies SwiGLU before emitting.

**Prompt passes** run 8 tokens against each weight chunk. The weights stream K-slice major (`[kc][group][core]`) with
x broadcast one 512-wide slice at a time, so a core keeps all its groups' accumulators (at most 40 groups x 16 rows x
8 tokens) and the down projection (K = 10240) fits in one launch. The kernel unpacks a row's 32 nibbles once and
multiplies them with each token's x (4 accumulators at a time: AIE2P has five accumulator registers, eight spill),
then folds the four 32-lane sums with one shuffle tree.

## Precision traps found on AIE2P

- **The core's default rounding mode is floor.** fp32 -> bf16 conversions on the cores (`accum::to_vector<bfloat16>`)
  rounded every GEMV input toward -inf: the chain's outputs were 2e-3 off a bf16 GEMV with the same inputs, and the
  en->ja sentence below came out 18 of 22 instead of 19 of 20. The converting kernels now call
  `aie::set_rounding(aie::rounding_mode::conv_even)`; the chain then matches NumPy bf16 math to 3e-6. (Found by
  feeding exactly representable inputs, +-1 with unit gains, and recovering the device's GEMV input by least squares:
  it was 0.996 for +1 and 1.0 for -1.)
- `aie::mmul<8, 8, 4, bfloat16, bfloat16>` is emulated (8 broadcast MACs per call); plain 32-lane bf16 MACs were ~3x
  faster for 8 tokens.
- `aie::tanh` and `aie::exp2` return bf16: a SwiGLU built on them is ~0.5% off per element. `chain.cc` computes exp
  in fp32 (range reduction + a degree-8 polynomial) and refines `aie::inv` with Newton steps; it costs nothing
  measurable (the mid launch is the same 1.59 ms either way under the same load).
- `aie::invsqrt` is an approximation; `chain.cc` adds two Newton steps (it did not change the outputs measured here).
- fp32 elementwise multiplies (emulated through bf16 products) are fp32-accurate: the residual update matches NumPy to
  1e-7.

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
part (attention over the cache, launch setup) is ~4 ms; attention with one RoPE table a token and fp32 norms instead
of the reference's per-layer float64 helpers took it from ~7 ms.

Prompt (8 tokens a pass, the 45-token paragraph): 0.64-0.71 s, 14-16 ms a token, under load average ~40 (one token a
pass through the chain: ~40 ms a token). Per weight byte the 8-token kernel streams 0.32 ms per token-layer against
0.55 for 4-token passes and ~1.3 for single tokens.

The bench (`bench.py`, 6 runs): on a quiet host (load average 4) prompt 416 ms for 45 tokens (9.2 ms a token), decode
30.1 ms/token (NPU 27.6), all six runs within 2%; under load average ~40, 639 ms and 41.1 ms/token (NPU 37.4).

### Against the ideal

Quiet host, the 45-token paragraph. The ideal is the weight stream at the 56.3 GB/s the NPU's shim DMA reaches
(`probe_stream.py --nchunks 4096`); compute is not the limit in decode (the GEMV inner loop runs ~3x faster than the
DMA feeds it).

| | ideal | measured | of ideal |
|---|---|---|---|
| decode, NPU part (25 launches) | 23.5 ms (1.32 GB at 56.3 GB/s) | 27.6 ms | 85% |
| decode, end to end | 23.5 ms | 30.1 ms | 78% |
| decode, mid launch (49.3 MB) | 0.875 ms | ~1.04 ms in the loop | 84% |
| decode, last launch (layer + head, 184 MB) | 3.26 ms | 3.38 ms | 97% |
| prompt, NPU part (8 tokens a pass) | 2.6 ms a token (layers only) | 7.3 ms a token (2.43 ms a layer pass) | 36% |
| prompt, end to end | 2.6 ms a token | 9.2 ms a token | 28% |

Where the 6.6 ms of decode goes: 25 launches x ~75 us of submit/complete is 1.9 ms; the in-launch DDR round trips of
the cross-core gathers (3 a layer) and pipeline fill ~2.2 ms; host attention, the KV cache and launch setup ~2.5 ms.
Moving attention onto the cores (one launch a token) would recover most of the first and last. The whole SoC's
LPDDR5X-8000 x 256-bit (256 GB/s) would allow 5.2 ms a token, but the NPU's DMA reaches about a fifth of that, and
that is the bound we measure against.

The prompt kernel is compute-bound: the 8-token passes stream weights at 15-22 GB/s (gate_up 21.8, down 20.3, qkv
16.1, o 15.0), i.e. unpacking a 16 x 32 nibble row and eight 32-lane bf16 MACs cost more than the DMA delivers.
Sixteen tokens a pass or a native bf16 `mmul` shape would be the next step; the host glue between passes (norms,
attention, RoPE for 8 rows) is the other 1.9 ms a token.

For comparison, the same int4 codes on the Intel NPU (PR #2391) decode at 34-39 ms/token, and the Hexagon V68 build
(`hexagon-llm`, Q8B) at 153 ms/token.

Against the float32 reference (`--check`, teacher-forced on our tokens), with the chain and the 8-token prompt passes:

| input | output | reference greedy = NPU | logit error, median (worst) |
|---|---|---|---|
| 会議は来週の月曜日に変更されました。 | The meeting has been rescheduled for next Monday. | 11 of 11 | 0.141 (0.247) |
| an English sentence (en->ja) | NPUがデコーダ層を処理し、ホストがキーバリューキャッシュと埋め込みテーブルを保持する。 | 19 of 20 | 0.189 (0.657) |
| a three-sentence Japanese weather paragraph | 44 tokens, a faithful translation | 43 of 44 | 0.186 (0.286) |

The same int4 math in NumPy (`plamo3_xdna.py --host`) gives the same tokens and errors; the misses are the int4
weights' (the Intel NPU build with the same codes: 11 of 11 and 19 of 20 on the first two).

