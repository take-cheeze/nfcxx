# PLaMo 3 Translate 2B on the Axelera Metis 113m

Two paths: the Voyager SDK's LLM compiler (`plamo3_ax.py`, `build.py`, `run_metis.py`), and our own int8 GEMM
programs on the card with the rest of the model on the host (`plamo3_hybrid.py`, `card_build.py` / `fused_build.py`,
`metis_gemm.py`, `axm_graph.py`). On 24 held-out translate prompts (`make_eval.py`: float greedy references), on h8 (Core 3 304, 6 GB):

| path | rows identical | reference tokens before the first difference | throughput |
|---|---|---|---|
| SDK, batch 1 | 9/24 | 413/938 (44%) | 3.4 tok/s |
| ours, batch 24 | 18/24 | 815/938 (87%) | 15.2 tok/s |
| ours, batch 64 (64 prompts) | 57/64 | 2259/2469 (91%) | 31.0 tok/s |

A serving load (the 64 prompts four times: 256 requests, 64 sequences in flight), card model `--rows 64`:

| scheduler | rows identical | tokens before the first difference | throughput |
|---|---|---|---|
| batches of 64, prefill then decode | 228/256 | 9036/9876 (91%) | 32.8 tok/s |
| continuous batching (`--rows 64`) | 222/256 | 8987/9876 (91%) | 38.4 tok/s |
| continuous, two groups of 32 in threads (`--groups 2`) | 226/256 | 9157/9876 (93%) | 43.5 tok/s |
| the same, weight prefetch and `down` summed on the card | 225/256 | 9135/9876 (92%) | 46.0 tok/s |
| the same, silu(gate) * up on the card (`--swiglu`) | 223/256 | 9010/9876 (91%) | 49.8 tok/s |
| the same, the whole MLP on the card (`--mlp`) | 225/256 | 9071/9876 (92%) | 64.1 tok/s |
| the same, the cores' MLP partials summed on the card | 225/256 | 9016/9876 (91%) | 66.9 tok/s |
| the same, the head's logits reduced on the card (`--head-gmax 42`) | 226/256 | 9074/9876 (92%) | 70.1 tok/s |
| one graph a layer, the residual stream on the card (`fused_build.py`) | 225/256 | 9055/9876 (92%) | 89.6 tok/s |
| the same, the MLP kernel's weights prefetched (two L1 slots) | 227/256 | 9076/9876 (92%) | 96.3 tok/s |
| the same, nq split over the cores' rows, qkv times its row scales on the card | 225/256 | 9055/9876 (92%) | 103.5 tok/s |
| the same, 2 torch threads a group, a 0.2 ms GIL switch interval | 226/256 | 9074/9876 (92%) | 112.9 tok/s |
| the same, the layer graphs' I/O in dmabufs, the groups' calls not serialized | 227/256 | 9077/9876 (92%) | 122.7 tok/s |
| the same at 128 rows a pass (the MLP kernel in 4 chunks), `--batch 128 --ctx 256` | 228/256 | 9080/9876 (92%) | 150.7 tok/s |
| native host kernels, common prefix once, long prompts first, groups merged at the end, `--batch 192` | 228/256 | 9080/9876 (92%) | 249.0 tok/s |
| the same at 160 rows a pass (the MLP kernel in 10 chunks), `--batch 240` | 228/256 | 9080/9876 (92%) | 255.1 tok/s |

## The SDK path (Voyager SDK 1.9, `axelera.transformers`)

The SDK's LLM path compiles Llama/Qwen3-style decoders: the backbone (all decoder layers, int8 SmoothQuant weights,
static KV cache) runs on the card; the embedding and the LM head run on the host. `plamo3_ax.py` maps PLaMo 3 onto it
(see its docstring for the four norms, the two RoPE tables and the fused projections).

```sh
python plamo3_ax.py check CHECKPOINT                    # eager SDK model vs the numpy reference (float)
python build.py CHECKPOINT CALIB.jsonl OUT --device cpu --num-cal 128   # PTQ + compile for METIS, max_seq_len 512
TOKENIZER_PYTHON=... python run_metis.py CHECKPOINT OUT --text "今日はとても良い天気なので、公園を散歩しました。"
```

`CALIB.jsonl` rows are `{"ids": [...]}` in PLaMo's translate-prompt format (we used Medusa's generated set). The float
model is 11 GB: PTQ runs on the CPU (~4 min with 128 samples), the compile takes ~16 min and 33 GB of RAM, so build on
a large host and copy `OUT` (without `quantized_model/`) to the machine with the card. `TOKENIZER_PYTHON` names a Python
with the tokenizer's dependencies (numba).

Things the SDK did not do for us:

- **`dtype=torch.float32` in the config.** Without it the default causal mask fails (`finfo(None)`).
- **`export_components_to_graph_modules()` before `optimize()`.** `from_pretrained` does it for the SDK's own models.
- **Two RoPE inputs.** The card's rotary op takes its cos/sin table in f32 only, and the compiler makes any op between a
  graph input and it f16, a slice included. So the local and the full layers' tables are separate backbone inputs, and
  `_SplitRope` splits the host's table in front of the backbone (the SDK's forward is reused).
- **A slim `model.axm`.** The compiled archive is 11.7 GB, 9.3 GB of it the float32 matrices from before int8 folding,
  which the program does not reference. `build.py` drops them (2.4 GB left; `--keep-float` keeps them). The members must
  be written whole: the runtime's loader rejects zip entries with data descriptors.

## Results (Metis 113m on a Core 3 304 host, 6 GB, PCIe Gen3 x2)

Greedy output matches the float reference token for token on the test sentence ("The weather is very nice today, so I
took a walk in the park."); the fake-quantized model on the host gives the same tokens.

| | ms |
|---|---|
| decode, a token | 220 |
| -- backbone on the card | 175 |
| -- LM head on the host (107520 x 2560, fp32) | 41 |
| prefill (padded to 512) | 1966 |

The backbone reads 2.4 GB of int8 weights a token: 175 ms is ~14 GB/s, compute is idle.
`run_metis.py` quantizes the host LM head to dynamic int8 (`quantize_lm_head`, 38 -> 8.5 ms) unless `--fp32-head`.

What the SDK will not do: batch (`compile_batch_size > 1 not supported yet`), and more than one AI core for an LLM
(`build.py --num-cores 4` compiles a byte-identical model.c: the LLM pipeline ignores num_cores). Its accuracy on
the 24 prompts is the 44% above.

## Our path: int8 GEMMs on the card, the rest on the host

Decode is bound by streaming the int8 weights, which costs the same for one row as for 128, so this path runs many
translations at once:

- **GEMMs** (`metis_gemm.py`): x [M, K] int8 (a host input) @ W [K, N] int8 (card DDR). Each 64-column block of W is
  one contiguous DDR range (stored blocked: a strided column copy splits into K transfers of 64 bytes, 0.1 GB/s),
  copied to L1, programmed into the IMC (<= 64 tiles of 64 x 64) and run on the M rows. K over 4096 runs in parts
  summed on the host. Output is fp16: the DPU takes the int32 sum through float18 (~2^-12 relative; float32 output
  gives the same error, int32 output is refused). On 4 cores the 26 MB down projection streams at ~23.5 GB/s.
- **One model, many graphs** (`axm_graph.merge_sharded`, `card_build.py`): switching between model instances costs
  ~3 ms a call (two instances of one program alternated: 4.5 ms a call against ~1.1). So all 24 x 4 layer matrices
  and the LM head are graphs of one "graph"-type .axm, the SDK's own format: one kernel per matrix shape (5 kernels;
  a core's code memory holds the one model.elf, 4 unrolled 4-core kernels already overflow it), every graph calling
  its shape's kernel once per core with that core's column share of the weights as its constant pool. A graph with
  one call list per core runs the cores in parallel (one list holding all four calls takes 5.1 ms, four lists 3.1).
  A graph's constant pool is the weights followed by the kernel's other constants (its DPU scale literal), kept.
- **Numerics** (`plamo3_hybrid.py`): weights int8 per output channel, GPTQ (`plamo3_gptq.py --bits 8 --group 0`
  on 8192 translate-prompt tokens; plain rounding: 86% in simulation, GPTQ 88%); activations per row, sent as two
  int8 rows (x = s (hi + lo / 254), ~15 bits, the weights streamed once): one int8 row a row gives 44% in
  simulation. The LM head is a card GEMM too: a host int8 Linear quantizes all rows with one scale, which made a
  row's logits depend on the rest of the batch.
- **Host** (`Hybrid`): norms, RoPE, attention over a per-sequence KV cache, SiLU, residuals, embedding. All prompts
  are prefilled together (their tokens are the rows of one pass), then all sequences decode together. The card
  combines a row's hi and lo parts in one datapath (`split`), so it returns one fp16 row a row. Decode attention
  multiplies a KV head's query heads with the cache slice as it lies: broadcasting the cache over the query
  heads made torch copy it every layer (60 of 140 s at batch 64 on h8's 5-thread Core 3).
- **Where a pass goes** (64 rows, 97 graph calls, ~350 ms on the card): kernels ~35% (they stream the weights
  at ~20 GB/s of DDR, near the ceiling), PCIe transfers ~45% (~1 GB/s; 180 MB a pass, most of it gate_up's
  output and down's input and output), ~0.6 ms a call fixed. So the kernels prefetch the next column block's
  weights into a second L1 slot while computing (`pipe`: -20% kernel time at 128 rows), and down sums its four K
  parts on the card (`psum`: each part's DPU adds the fp16 block so far, read back through IFD 1), a quarter of
  its output to send. A row's hi and lo parts are adjacent input rows: an IFD loop stride must stay under 128
  rows. 128 rows a pass compile and run, but cost almost twice 64 (transfers scale with rows), and decode fills
  them only with many sequences in flight: slower here (40 tok/s).
- **SwiGLU on the card** (`swiglu_kernel.py`, `card_build.py --swiglu`): core c takes intermediate columns
  [c I/4, (c + 1) I/4) of both gate and up, so it returns its quarter of silu(gate) * up (half the gate_up output).
  The DPU needs the true values: the row scales come as a second input (the graph takes both inputs as one byte
  buffer), the column scales are per-graph constants after the weights (found in a compiled placeholder by a
  marker value), SiLU is the SDK's chained piecewise-linear table (`llm.luts`, 2 x 16 bins over [-6, 6]: 89% in
  simulation, as exact SiLU). DPU traps: the units of a datapath go IFD 0, MVM, IFD 1, DPU, ODR; IFD 1 fed from
  two buffers misaligns; a buffer the DPU reads directly must be 1-D and indexed by a loop inside the DPU block,
  and too many such values fail register allocation. So the GEMM datapaths apply the row scale (IFD 1, one
  buffer) and write g and u side by side; one elementwise datapath then streams (g, u) and their column scales.
- **The whole MLP on the card** (`card_build.py --mlp ACT_SCALES.json`): core c's quarter of the intermediate
  columns is exactly down's K part c, so each core runs gate/up, SwiGLU, quantizes act and multiplies it by its
  rows of down; the graph returns the four partial products (the host sums them), and neither gate_up's output nor
  down's input crosses PCIe. act is quantized at a fixed per-layer scale (calibrated max x 2 / 127 on the GPTQ
  calibration tokens, folded into up's column scales) into three int8 parts (v = p0 + p1 / 254 + p2 / 254^2:
  a row's small values keep their precision); rounding on the DPU is v + 1536 - 1536 (float18 has a 10-bit
  mantissa), the int8 cast saturates. In simulation (`sim --silu-luts 2 --down-scale`) as accurate as the host
  MLP. Trap: DPU literal constants of later datapaths are staged by the compiler at L1 offset 0, over buffers
  earlier datapaths still read (row 0 of g/u came out inf in some lanes): the quantize and down datapaths take
  their constants through IFD 1 from a buffer of ours, and the SiLU LUT is loaded into registers once (`A.init`).
- **Summing across cores on the card** (`post_kernels.py`, `axm_graph.merge_sharded(post=...)`): every core's call
  list in an MLP graph has a second kernel, which waits for all cores (`c2c_init` + `c2c_barrier(4)` patched into its
  C, as the SDK's multicore wrapper does) and sums its quarter of the columns of the four partials (in a scratch
  pool on the card). The graph returns 0.33 MB instead of 1.3 MB: 6.0 -> 5.4 ms a call. With this sixth kernel the
  code memory image reached ~63.6 KB of 64 KB and the qkv graphs silently returned the first-run layer's result;
  the merge now puts every task stream in DDR (`streams_to_ddr`, image ~33 KB). See `taskstream/README.md`.
- **The LM head's argmax, mostly on the card** (`card_build.py --head-gmax 42`, `post_kernels.py` gmax,
  `Hybrid.head_argmax`): the head graph's logits (13.8 MB at 64 rows: ~13 ms of PCIe and ~20 ms of host unpacking a
  pass) stay on the card. A second kernel on each core multiplies them by their column scales (the ranking needs
  them) and keeps each lane's maximum over groups of 42 column blocks (`A.max` on the DPU): [rows, 4 cores, 10
  groups, 64] fp16, 0.33 MB. The host takes a row's best entries (up to 4, those within 0.4% of the best: the card
  rounds through fp16), recomputes their 42 columns each from the float hidden row and the head's int8 weights
  stored transposed (`head.qT.npy`, made on first use) and takes the argmax: 25.4 -> 15.3 ms a pass.
- **One graph a layer, the residual stream on the card** (`fused_build.py`, `layer_kernels.py` nq,
  `axm_graph.merge_chain`): a layer's graph runs, on every core, o -> nq -> the MLP -> nq -> the next layer's qkv
  (the last layer: the head and its gmax). nq is the work between the GEMMs, on the DPU over whole rows: the
  post-norm (`dpu_reduce` add over the 64 lanes; 1/sqrt is the SDK's chained inv-sqrt table, ~35% off over
  [1e-8, 1e8], then four Newton steps: Omega has no RSQRT or RECIP op), the residual add, the next norm, and the
  quantization of the next GEMM's input to hi/lo int8 with a per-row scale (`max_reduce`; 1/max as rsqrt^2). Each
  core takes a quarter of the rows: every buffer nq touches is row-major at 5120 bytes a row (the row scales padded
  to that), so a core's call with its arguments 16 rows further takes rows 16 c .. (the kernel writes only those:
  checked); o's program declares the full width and writes its quarter of the columns at its offset. Every kernel
  reading other cores' rows or columns starts with a barrier. The
  residual stream stays on the card in fp16 (a slot per group of sequences; the graphs are per group, sharing the
  weight pools); the host sends att and gets qkv (the qkv kernel multiplies by the row scales: a second input
  through IFD 1): 3 calls and ~2.4 MB a layer become 1 call and ~0.9 MB, and the host no longer does norms,
  quantization or the residual. Float18 for the residual stream
  costs nothing measurable (`sim --resid card`: 55/64 against 56/64 for float32). Per layer on the card: o 0.4,
  nq 0.14, MLP 3.5, nq 0.18, qkv 0.58 ms (6.6 ms a graph with the transfers). The MLP kernel prefetches its next
  weight block into a second L1 slot while a block computes (4.1 -> 3.4 ms: ~23 GB/s, the DDR's rate). To fit
  L1 its act buffer is fp16 (gate/up's must stay float32: fp16 there came out inf), and down has slots of its own
  (one pair of slots for both loops fails alto's tiling: "Variable mismatch for block"; a copy issued before
  other datapaths and waited after them: "DMA POLL ... has no matching pending START"). Traps: two `add_reduce`-then-multiply-add sequences with different constant
  registers failed a DPU lowering assertion (one eps for both); an AxScript program's DDR outputs lie in their
  declaration order.
- **128 rows a pass** (`fused_build.py --rows 128`): at 64 rows the MLP kernel's L1 (~43.8 KB a row: x's hi/lo
  rows, gate/up in float32, act, its 3 int8 parts, down's output) plus the 4 weight slots fill most of the 4 MiB.
  With `--chunks 4` (`swiglu_kernel.source(chunks=)`) gate/up, SwiGLU and the quantization run over quarters of the
  core's intermediate columns in turn (`gu_order` stores the weights per chunk, gate then up, so the prefetch still
  takes the next block in order), and only q, row-major over all chunks, stays whole for down: ~25 KB a row (q
  chunk-major made down's IFD loop stride 3840; it must stay under 128). One core alone: 1.94 ms at 64 rows, 3.04
  at 128; on 4 cores in a layer graph 3.5 -> 3.8 ms for twice the rows (o 0.54, the nq 0.24 + 0.33 ms). The host
  then needs more sequences in flight to fill a pass: `--batch 128` (64 a group; the fp32 KV caches at `--ctx 512`
  overflow h8's 7 GB, the eval's longest sequence is 171 tokens: `--ctx 256`). 279 passes of 82.9 rows used; batch
  96: 137.1, 160: 146.2 tok/s.
- **Scheduling** (`Hybrid.serve`): continuous batching. Every pass carries `--rows` rows: one token of every
  decoding sequence, the rest prompt tokens of the sequences being prefilled (a waiting prompt takes a slot when
  one ends), so a batch's short translations do not leave rows idle until its longest ends. `--groups 2` serves
  two groups of sequences from two threads: while one group's GEMM is on the card the other does its host work
  (norms, attention, quantization: ~150 ms a pass on h8, which the card otherwise waits for). Past that, h8's
  five threads are the limit (2 x 64 sequences or 3 groups: no faster). Two host threads must not starve the card's
  runtime: a card call releases the GIL but takes it back on return, and with Python's default 5 ms switch interval
  a busy host thread held it ~2.5 ms on average (a 6.6 ms layer call took 9.2 ms; `sys.setswitchinterval(2e-4)`:
  6.9 ms); and torch's default 5 threads in each group's thread oversubscribe h8's 5 cores (calls 8.7 ms).
  `--threads` defaults to (cores - 1) / groups: 2 on h8 (3: 91 tok/s, 1: 105, 2: 112.9). The card is now ~90% busy.
  The fused model's graphs then run on dmabufs (`input_dmabuf`/`output_dmabuf`, `axr.run_graph_model_instance`
  with fds: 6.5 -> 6.2 ms a layer call) and without the host lock: the groups' graphs touch disjoint buffers on the
  card, and two threads calling at once overlap one's transfers with the other's compute (7.35 -> 6.49 ms a call
  alternating, outputs identical; 12 runs of the eval clean). Make the `DmaBufAllocator` once: two threads making
  their own at once lost a buffer, and that thread's prompts went unserved (a thread's exception now fails the run).
- **The host half natively, and fuller passes** (2026-12-24, limiter off; `host_kernels.cpp`, `Hybrid.serve`): the
  runs above lost time in three places.
  - Passes were 65% full, mostly for a benchmark's end: the queue ran dry and a few long translations went on alone.
    Now the longest prompts go first, the tokens all prompts start with (8 here) are run once a group, and when the
    queue is empty and both groups fit one pass, one takes over the other's sequences (`_Merge`; the KV cache is
    shared, so only bookkeeping moves). 279 -> 178 passes with 192 sequences in flight. 188.4 tok/s with this alone.
  - Host work was ~170 ms of thread time a pass in torch. `host_kernels.cpp` (AVX2, built on first use) goes from the
    card's qkv buffer to o's input buffer in one step: q/k norms, RoPE, the KV cache, attention, hi/lo int8. The KV
    cache is fp16 (half the memory: 192 sequences in ~3.2 GB). The outputs of all 256 requests equal the torch path's.
  - Host threads slow the card calls: a layer call took 8.9 ms with 3 workers and 7.7 alone. The host half fits
    in the other group's card call, so 0 to 2 workers all give ~249 tok/s, 3 give 224 (`--workers`; with --host-io below 2 are best, the default).
  - The card is now in a call 97% of the time. A 128-row layer call is 5.9 ms of kernels and ~1.8 ms of transfers and
    fixed cost, and the two groups' calls did not overlap (one served every 7.7 ms). 160 rows a pass
    (`fused_build.py --rows 160`, 10 chunks: ~20.5 KB of L1 a row) spread the weight stream over more rows. It
    needs a long queue to pay off:

    | 512 requests | passes | rows used | tok/s |
    |---|---|---|---|
    | before (torch, `--batch 128`, 128 rows) | 459 | 100.8 | 181.7 |
    | 128 rows, `--batch 192` | 341 | 123.7 | 263.1 |
    | 160 rows, `--batch 256` | 275 | 153.4 | 290.7 |
    | the same with `--host-io` (below) | 275 | 153.4 | **354.2** |

  - No gain: the runtime's `double_buffer` (a depth-2 pipeline: a call returns the result of the call two before) left
    a layer call at 7.7 ms and failed a DMA transfer on this graph-type model; neither did the PCIe ASPM policy or the
    CPU's energy preference.
- **Transfers beside the kernels** (2026-12-24; `fused_build.py --host-io`, `card_dma.cpp`): the driver calls inside a
  160-row layer call are upload 0.63 ms, kernels 6.55, download 0.8-0.9, ~0.5 of setup, and `run_graph` lets no
  other thread's call in before its own download is done (two threads: 8.7 ms a call, as one). So the graphs got no
  inputs and outputs (the runtime accepts that), each group has an att and an out buffer of its own in the pool, and
  the host moves them with the driver's DMA ioctl on device files of its own while the other group's kernels run:
  6.93 ms a call, the outputs bit-identical. 290.7 -> 342 tok/s with one host worker, 354 with two (one run each).
  - The runtime does not tell the pool's address. `cd_watch` hooks libaxldev's `ioctl` for the runtime's upload of h
    (`start_g`, the one graph input left) and notes where it goes; random rows must read back from there before
    anything is written (`CardGemm._host_io`). This leans on the runtime's one fixed pool and on the driver's ioctl
    ABI (SDK 1.9.0, driver 1.8.6): an update needs a look.
  - S1, D and head are still shared by the groups: right only because the runtime runs one graph at a time.
- **Several column blocks an IMC load, 240 rows a pass** (2026-12-24; `fused_build.py --band`, `metis_gemm.source_band`,
  `swiglu_kernel.source(band=)`): past 160 rows the MLP was bound by arithmetic, not by its weights (18-20 us for each
  further row). The IMC is 4 weight sets of 8 x 8 tiles and one instruction multiplies up to 8 x 8 of them, but with
  one 64-column block loaded a row's input is streamed again for every block. With 2 blocks loaded (the MLP, qkv, the
  head) it goes in once for both. The outputs are bit-identical (2-layer models, all graphs; 512 requests, all tokens).

  | us a kernel | rows | o | nq | MLP | nq | qkv | a call, two threads | a row |
  |---|---|---|---|---|---|---|---|---|
  | one block a load | 160 | 599 | 302 | 4053 | 414 | 778 | 6.80 ms | 42.5 us |
  | one block a load | 224 | 779 | 413 | 5198 | 567 | 958 | 8.72 ms | 38.9 us |
  | `--band` | 240 | 824 | 430 | 4054 | 602 | 977 | 7.90 ms | 32.9 us |

  | tok/s | 512 requests | 1024 requests |
  |---|---|---|
  | 160 rows, `--batch 256` | 354.2 | 366.3 |
  | 240 rows `--band`, `--batch 384` | 407-419 | **442.4** |

  - At 160 rows `--band` alone gains 1%: the weight stream bounds the MLP there. The gain is the 80 rows more. 256 rows
    miss the 4 MiB of L1 by 2%.
  - A pass now takes longer than its card calls: a group's host half and transfers are about as long as the other
    group's call. More host threads do not help (2, 3, 4 workers: 419, 420, 425 tok/s, within the noise): a third
    group does (below).
  - 4 blocks a load, in two parts to save L1, came out as zeros: alto programs the whole IMC buffer on every load, the
    part not given with zeros (a part in other rows does not compile). o in fives was slower than singly.
- **Three groups, and the norms' copies beside their arithmetic** (2026-12-25; `--groups 3`, `layer_kernels.nq_source(chunks=)`),
  240 rows `--band --host-io`, 3 workers:

  | tok/s | 512 requests | 1024 requests |
  |---|---|---|
  | two groups, `--batch 384` | 406 (2 workers) | 449.2 |
  | three groups, `--batch 576` | 412.2 | 480.0 |
  | two groups, nq in chunks | | 453.1 |
  | three groups, nq in chunks | 404.7 | **487.7, 488.8** |

  - With two groups the card had no call for 18% of a run (512 requests, before nq in chunks), with three 5% (1024,
    after): the card bounds long queues again. Three groups need more sequences in flight, so a short queue gains nothing (more passes run part full at its
    end), and more memory (5.8 GB at most, of h8's 7).
  - nq took all its rows in, computed, and sent all out: about half its time was copies. It now takes a core's rows
    in 4 chunks through two sets of L1 buffers. A DMA channel takes one copy at a time (a second start waits for the
    first), so its inputs had to lie side by side in the pool ([O | h], [D | x]) to be one copy. nq after o 434 ->
    328 us, after the MLP 605 -> 436, a call 7.87 -> 7.41 ms (two threads, a 2-layer model); bit-identical.
  - What is left of nq is arithmetic (297 us on a core alone, with or without the chunks). Splitting its sums and
    maxima into 2 or 4 independent chains did not shorten it.
- Below AxScript: `taskstream/` builds the same card model from task streams of our own (the SDK's ATEX task
  model, packer and C renderer, no alto passes); `taskstream/README.md` writes up what patching the card at each
  level gave and the traps.
- h8 is shared: another session's NPU jobs take `~/cache/npu.lock`; run under `flock ~/cache/npu.lock` to time.

```sh
plamo3_hybrid.py pack CHECKPOINT PACKED                      # int8 per channel (RTN) + float tensors
plamo3_gptq.py CHECKPOINT GPTQ --bits 8 --group 0 --ids CAL_IDS.npy
plamo3_hybrid.py pack-gptq PACKED PACKED_GPTQ --gptq GPTQ
plamo3_hybrid.py sim PACKED_GPTQ EVAL.jsonl [--mant-bits 11]  # the card's arithmetic on the host
plamo3_hybrid.py calib PACKED_GPTQ CAL_IDS.npy --out ACT_SCALES.json   # the MLP act's per-layer scales
card_build.py PACKED_GPTQ card64h.axm --rows 64 --mlp ACT_SCALES.json --head-gmax 42   # 73 graphs, 2.6 GB
plamo3_hybrid.py run PACKED_GPTQ EVAL.jsonl --card card64h.axm --batch 64 --rows 64 --groups 2   # on the card host
fused_build.py PACKED_GPTQ fused128.axm --act ACT_SCALES.json --rows 128 --groups 2   # 50 graphs, 2.6 GB
plamo3_hybrid.py run PACKED_GPTQ EVAL.jsonl --card fused128.axm --batch 128 --rows 128 --groups 2 --ctx 256
fused_build.py PACKED_GPTQ fused240q.axm --act ACT_SCALES.json --rows 240 --groups 3 --host-io --band   # the fastest for long queues
ruby taskstream/fused_build.rb PACKED_GPTQ fused240r.axm --act ACT_SCALES.json --axkernelcc VENV/bin/axkernelcc  # the same, no Python
plamo3_hybrid.py run PACKED_GPTQ EVAL.jsonl --card fused240q.axm --batch 576 --rows 240 --groups 3 --workers 3 --ctx 256
host_kernels.py      # the native host half against torch, on random data
layer_kernels.py nq [--mode cat|sum]      # nq alone on one core, against numpy
```

## Serving without Python: `plamo3_serve`

`plamo3_serve.cpp` is `plamo3_hybrid.py run` for a `--host-io` model as one C++ program over the SDK's C runtime
(`libaxruntime.so`): the scheduler, RoPE, the head's rescoring and the transfers, on the same `host_kernels.cpp` and
`card_dma.cpp`. The card's host needs g++ and the runtime, no venv. `taskstream/fused_build.rb` builds the model without Python too.

```sh
AXELERA=~/voyager-sdk/venv_1.9.0/lib/python3.12/site-packages/axelera ./build_serve.sh plamo3_serve
./plamo3_serve run PACKED_GPTQ fused240q.axm EVAL.jsonl --dump out.json     # speed and agreement, as plamo3_hybrid.py run
./plamo3_serve serve PACKED_GPTQ fused240q.axm --port 39506                 # a worker, until SIGTERM
./plamo3_serve ask HOST:39506 EVAL.jsonl --clients 8                        # its client
```

`serve` is an onnx-remote worker (`tools/onnx-remote-workers`): `capabilities`, and `generate(ids, lens, max_new)` ->
`(ids, lens)`, all INT32 vectors: the prompts' tokens one after another, each prompt's token count and its limit; the answer's
tokens (greedy, a stop token kept) likewise. Whole requests cross the network rather than graph runs, because a pass is 25
card calls with the KV cache between them on the host. Requests that arrive together share the passes; the tokens that all
prompts of one request start with are run once. It listens on every interface without authentication, as the other workers do.

Results on h8 (`fused240q.axm`, 576 slots, 3 workers, one run each):

| | 512 requests | 1024 requests |
|---|---|---|
| `plamo3_hybrid.py run` | 404.7 | 487.7, 488.8 tok/s |
| `plamo3_serve run` | 440.5 | 507.4 |
| `plamo3_serve ask`, one client | – | 510.5 |
| `plamo3_serve ask`, 8 clients | 370.1 | – |

All 512 and all 1024 answers are the Python server's, token for token, in each of these. Eight clients are slower than one:
requests are served in order of arrival, so the longest prompts of all do not start first, and each request runs its shared
prefix itself. Loading takes 4–9 s.

`test/run.sh` (CI: `tools/onnx-remote-workers/check.sh`) checks it without a card or the SDK, on a small model whose card half
is `test/fake_card.cpp`: every way of batching gives the tokens of prompts sent one by one.
