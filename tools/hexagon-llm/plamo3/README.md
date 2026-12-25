# PLaMo 3 Translate 2B on the Hexagon cDSP (onnx-remote, tinygrad-generated HMX programs)

## Radxa Dragon Q8B (SC8280XP, V68)

`export_q8b.py` and `run_q8b.py` use the form `../qwen3` found fastest on the Q8B: group-wise int4 matrices on the fork's
threaded HMX int4 GEMM, the q/k norm and RoPE before the transpose to heads, and few large programs. Two more changes are
specific to PLaMo:

- **8 rows a pass** (`--rows 8`). The GEMMs are bound by reading the weights, so device time does not depend on the rows,
  and prompt-lookup drafts accept nothing on translation. Fewer rows cut the host<->board transfer.
- **Attention without a concat** (the default; `--concat-attn` builds the earlier form). The cache (256 slots, K kept as
  `[nkv, hd, C]`) and the block's 8 keys are two score matrices sharing one softmax: a max over both, exp, and the two
  P @ V products summed and divided by both sums. With `Concat(cache, block)`, the K transpose took the whole cache each
  layer, and wherever the boundary fell inside a 32-row block or a 128-lane vector, the fork built those vectors lane by
  lane (0.4 ms a layer). At 256 + 8 = 264 positions the softmax also split as 3 x 88, scalar code (0.8 ms a layer); 248
  slots made that 256 (0.181 s/token). The block's 8-key products run as Mul + ReduceSum on the HVX: as HMX MatMuls with
  N = 8, the kernels reading their output got wrong values on the device. Keep the cache a multiple of 128.
- **The block written into the cache first** (the default; `--split-scores` builds the two-score-set form above). Each
  layer writes the block's keys and values into their slots (the `wsel` / `wmask` products the next cache needed anyway)
  and attends over the 256 slots alone: one max, exp, sum and P @ V. The mask then covers the slots after the writes
  (`[rows, 256]`; `run_q8b.py` converts its block-form mask with `slot_mask`, so the host's layout and `--batch` stay as
  they were). The second score set's 32-partial reductions had rendered lane by lane, about 0.3 ms a layer. Programs of
  the earlier forms need `run_q8b.py --block-mask`.
- **The q and k norms with the mean's scale and eps before the sum** (`rms_head`). With them after it, the norms' second
  reduction stage (32 partials per head) rendered lane by lane in the fork, 0.13 ms a layer; summing `x^2 / 128 + eps / 128`
  leaves the sum alone before the `Sqrt`, which the fork keeps as 32 x 32 transpose blocks.
- **The fork's row reductions** (onnxsim/tinygrad#20). The softmax's second-stage max and sum (192 groups of 128 floats)
  had 64 groups as lanes and a scalar load per element, 434 us a call. They now load whole rows and transpose 32 x 32
  blocks in registers.
- **The fork's int4 GEMM in chunks, codes by user DMA** (onnxsim/tinygrad#21). The threaded kernel handed its helpers one
  slice and its HMX thread one ready flag per group of 4 K tiles. Those handoffs took 0.9 of the 2.15 ms of a 2560 x 20480
  GEMM, so the kernel was bound by neither DDR nor the HMX. It now hands out chunks of up to 8 groups, and the user DMA
  engine copies the codes into VTCM three column blocks ahead (2.15 -> 1.36 ms). The outputs are bit-identical. The int4
  GEMMs went from 109 to 65 ms a pass.
- **The LM head and the token choice on the DSP** (`--head 1`, in the last program). A pass returns one token id per row
  (`token_out`) instead of the hidden state. A plain `ArgMax` over the 107,520 logits compiles to slow reductions (35 ms in
  the model), so the graph takes it in two levels: `ReduceMax` per block of 128 logits, `ArgMax` over the block maxima,
  `GatherElements` of the winning block, `ArgMax` inside it (0.25 ms).

```sh
export_q8b.py CHECKPOINT blk --chunk 6 --rows 8 --terms 1 --head 1   # 4 programs x 6 layers, int4, 256 cache slots
../qwen3/compile_blocks.sh blk tghx           # TINYGRAD_ROOT, HEXAGON_SDK_ROOT, HEXAGON_TOOLCHAIN (v68 by default)
# (not ./compile_blocks.sh: that one, for export_chunks.py, leaves ONNX_Q4_HMX off, and the int4 GEMMs become generic kernels)
TOKENIZER_PYTHON=... run_q8b.py CHECKPOINT tghx --host BOARD --rows 8 --text "会議は明日の午前十時に始まります。" --target English
run_q8b.py CHECKPOINT tghx --host BOARD --rows 8 --warm --eval-ids prompt_and_fp32_output.npy --eval-from PROMPT_LEN   # teacher-forced
```

Without the tinygrad fork, nfcxx compiles the same programs from standard ONNX ops (`docs/notes/uop-onnx-dsp.md`):

```sh
export_q8b.py CHECKPOINT nb --chunk 6 --rows 8 --head 1 --std --nbits   # MatMulNBits, RMSNormalization, RotaryEmbedding, ...
../common/compile_nfcxx.rb nb/chunk_00_05.onnx tghx/chunk_00_05.tghx   # HEXAGON_SDK_ROOT, HEXAGON_TOOLCHAIN
```

Without `--nbits` the int4 matrices are standard `DequantizeLinear` + `MatMul`, and onnxsim fuses each pair into the same
`MatMulNBits` (`python -c 'import onnx, sys; from onnxsim import fuse_dequantize_matmul_nbits as f;
onnx.save(f(onnx.load(sys.argv[1])), sys.argv[2], save_as_external_data=True)' blkstd/chunk_00_05.onnx nb/chunk_00_05.onnx`).
The export writes the int4 weights to `chunk_*.onnx.data` as it makes them and keeps one layer's float32 weights at a time;
`compile_nfcxx.rb` reads a weight from the external data when it packs it into `blob.bin`. For the whole decoder as one
program (`--chunk 24`, 2026-12-11): the export takes 1.9 GB of memory (the rest of its RSS is the mapped checkpoint) and 33 s,
where it took more than 6.9 GB before its save step and over 16 minutes (earlier builds needed caps above 14 GB); the compile
takes 0.36 GB, was 6.9 GB; `--nbits` needs no fusion step. The artifact is byte-identical.

The programs have the same inputs and outputs, so `run_q8b.py` runs them as it runs the fork's.

`--chunk 24` makes the whole decoder one program (1.39 GB, 48 cache states: the worker sends their residency in a header).
`compile_nfcxx.rb --keep-hmx` holds VTCM and the HMX context across runs (one such program per worker; ~0.2 ms a run).
Measured on the 32 sentences (2026-12-10): 4 chunks 0.102 s a pass; one program 0.088 s (9.4 tokens/s), the same tokens.

`export_q8b.py ... --scatter` (and `run_q8b.py --scatter`) writes the block's rows into the caches with ScatterElements at an
int64 `wslot` instead of rewriting both whole caches every layer; a padding row repeats the last real row. nfcxx computes the
attention as one kernel over the key blocks the mask leaves open. One program with both, 32 sentences (2026-12-10): 0.076 s
a pass (10.8 tokens/s), the same tokens as above, teacher-forced 45 of 46 and 28 of 30 as before. Per pass on the device:
the int4 GEMMs 60.6 ms (the weights at ~23 GB/s), attention 1.8 ms (12.5 as three kernels over all 256 slots), cache writes
1.4 ms (4.0), SiLU * up 1.9 ms (4.5), ~6 ms between the 872 calls.

### Drafts in the rows a decode pass leaves empty (`--draft-heads`, `--draft-tree`)

A pass computes 8 rows and plain decoding uses one. Two Medusa heads (each two blocks `h + silu(W h + b)` on the last hidden
state, then the model's own LM head) guess the tokens after the next one. The next pass runs the next token and a tree of 7
guesses. The guesses that turn out to be the greedy choices are kept, so the output is plain greedy decoding's.

```sh
export_q8b.py CHECKPOINT nb --chunk 24 --rows 8 --cache-len 256 --head 1 --std --scatter --nbits --draft-heads HEADS.npz
run_q8b.py CHECKPOINT tghx --host BOARD --rows 8 --cache-len 256 --scatter --draft-tree --batch-file sentences.txt
```

`HEADS.npz` holds `W` [heads, blocks, 2560, 2560] and `b` [heads, blocks, 2560], trained by
`../../npu-zenpu/plamo3/medusa_train.py` (the file itself is not in the repository; the heads measured here are the Intel NPU's). `--no-drafts` decodes plainly with the same program. `--draft-tree` also keeps the start that a prompt shares with
the one before it. On the device:
- The LM head runs the rows and both heads' guesses as one 24-row GEMM: 8.1 ms against 6.2 for 8 rows.
- `TopK` returns the 4 best ids a row from the fp16 logits (0.46 ms; 2.4 before it compared them as integers).
- `gate | up` stays fp16 from its GEMM through SiLU * up to the next GEMM, and the cache writes copy whole runs at `wslot`.
  These two apply to every `--scatter` build and pay for most of what the draft heads add.

The 32 sentences, one at a time, client on the board (2026-12-24, 100 Mbit/s link; decode passes only, prompts excluded):

| build | per pass | tokens a pass | tokens/s |
|---|---|---|---|
| the 0.076 s build above, prompts' common start kept | 0.074-0.076 s | 1.00 | 13.1-13.6 |
| draft heads, `--no-drafts` | 0.073 s | 1.00 | 13.7 |
| draft heads | 0.073-0.074 s | 1.78 | **24.1-24.3** |

Heads that also see the tokens known so far (2026-12-25; trained as below, then `--draft-heads` with `--draft-k 3`): head 1 sees the token just chosen, heads 2 and 3 also the
best guesses before theirs. Each takes its own sweep of the LM head, over the 32,768 tokens translations use most. Both builds on
one worker, whose passes were slower for both than in the table above:

| heads | texts | per pass | tokens a pass | tokens/s |
|---|---|---|---|---|
| two, hidden state only | the 32 sentences | 0.0796 s | 1.78 | 22.3 |
| three, chained | the 32 sentences | 0.0812 s | 1.92 | **23.7** |
| two, hidden state only | 44 held-out texts | 0.0803 s | 1.61 | 20.0 |
| three, chained | 44 held-out texts | 0.0814 s | 1.72 | **21.1** |

On the worker of the table above the chained heads ran at 24.7-24.8 tokens/s. The held-out texts are in neither heads' training
data. 43 of the 44 outputs are the same in both builds; for the other one, the chained build gives its own `--no-drafts` output.

Training them, in `../../npu-zenpu/plamo3` with a CUDA GPU (8 GB is enough; QDIR is `plamo3_gptq.py`'s output, see the README there):

```sh
S="--wiki-ja wiki-ja.parquet --wiki-en wiki-en.parquet --web-ja web-ja.parquet --web-en web-en.parquet"
python medusa_train.py --gptq QDIR gen a.jsonl --n 16000 --seed a $S
python medusa_train.py --gptq QDIR gen b.jsonl --n 24000 --seed b $S
python medusa_train.py --gptq QDIR gen c.jsonl --n 1200 --seed c $S
python medusa_train.py holdout c.jsonl a.jsonl,b.jsonl held.jsonl    # the texts of c that a and b do not have
for x in a b held; do python medusa_train.py --gptq QDIR feats $x.jsonl $x.pt; done
python medusa_train.py --gptq QDIR train a.pt,b.pt HEADS.npz --k 3 --epochs 4 --blocks 2 --cond 256 --chain --dropout 0.2  # 35 minutes
python medusa_train.py --gptq QDIR eval held.pt HEADS.npz --trees
```

| file | Hugging Face dataset | path |
|---|---|---|
| wiki-ja | wikimedia/wikipedia | 20231101.ja/train-00001-of-00015.parquet |
| wiki-en | wikimedia/wikipedia | 20231101.en/train-00001-of-00041.parquet |
| web-ja | HuggingFaceFW/fineweb-2 | data/jpn_Jpan/test/000_00000.parquet |
| web-en | HuggingFaceFW/fineweb | sample/10BT/000_00000.parquet |

The heads measured above differ from this in their data, so expect similar numbers, not the same ones:
- Set a came from an earlier script: Wikipedia only, translated by the bf16 model instead of the int4 one.
- `gen` goes from short to long prompts and ran out of the GPU's 8 GB near the end: a has 15,888 texts (875 thousand output tokens),
  b 23,040 (1.08 million). `gen` resumes when it is started again.
- c was stopped at 256 texts, of which 244 are not in a or b. They are its shortest (at most 35 prompt tokens), so the held-out
  texts say nothing about long ones.

With the prompts' passes counted: 11.6-11.9 tokens/s before, 18.5-18.8 with drafts. All 313 output tokens are the same in every
run. These rates leave out the prompt, so they do not compare with the 10.8 above. `test_draft_tree.py` checks the tree, the
masks and the slot reuse on the host with a stand-in model.

The weights are read by the user DMA alone. Letting a helper `l2fetch` 2 to 4 of every 8 column blocks beside it made the GEMMs
6-10% slower in a one-layer program.

On a 100 Mbit/s link, loading 1.4 GB from the host takes over two minutes. Copying the program to the board and running
`run_q8b.py` there with `--ids-file` (token ids, no tokenizer needed) loads it in about 3 s.

`export_q8b.py ... --chunk 24 --std --loop` takes token ids and positions and makes the embedding (int8), masks and cache
selectors on the device; `run_q8b.py --loop N` decodes N tokens a call. The tokens match, but it is not faster: one token a
call runs at the one program's 0.088 s (before --scatter), and the steps after a stop token are wasted (16 a call: 6.2 tokens/s).

`TOKENIZER_PYTHON` names a Python with the checkpoint's tokenizer dependencies (numba, transformers). The programs are 314,
318, 318 and 464 MB, under the worker's 512 MB cap. The first run in a worker sends the empty caches in full (25 MB); later runs
pass `--warm` to send none (the old slots stay masked).

### Measured (2026-12-09)

| build | s/token | device per pass | transfer per pass |
|---|---|---|---|
| 3 x 8 layers, 32 rows, LM head on the host | 0.269 | 0.167 s | 0.076 s |
| 8 rows | 0.229 | 0.168 s | 0.021 s |
| 4 x 6 layers, head and two-level argmax on the DSP | 0.194 | 0.181 s | 0.012 s |
| the same, 248 cache slots | 0.181 | 0.169 s | 0.012 s |
| the same, gigabit link | 0.178 | 0.174 s | 0.004 s |
| 256 slots, attention without a concat, the fork's row reductions | 0.153 | 0.151 s | 0.002 s |
| the same, int4 GEMM in chunks with the codes by DMA (tinygrad#21) | 0.116 | 0.102 s | 0.002 s |
| the 0.116 build, the K = 2560 int4 GEMMs at DMA speed (tinygrad#22) | 0.100 | 0.096 s | 0.004 s |
| the 0.116 build, the block written into the cache first, q/k norms summed whole (2026-12-10; apart from the row above) | **0.095** | 0.092 s | 0.003 s |

(The 0.116 row is 8.6 tokens/s. The 0.100 row is 10.0 tokens/s on 32 sentences; the #21 build ran 0.104 s/token, device 0.100 s, on the same day. On 2026-12-10 the 0.116 build measured 0.105 s/token, device 0.101 s, on a three-sentence
text; the 0.095 build measured on the same text right after. Its one layer runs 737 us of kernels besides the int4 GEMMs,
against 1145 us; the 32-sentence run's output tokens and the teacher-forced agreement below are unchanged.) The prompt took 1.55 s for 57 tokens on the 0.194 build. Teacher-forced on the fp32 model's own greedy translations, int4 round to nearest
picks the same token on 45 of 46 (ja->en) and 28 of 30 (en->ja) output steps, with the head on the DSP too. On the device,
about 65 ms of the 102 is int4 GEMMs (the head's 7.5 ms included; 109 ms before tinygrad#21); the rest is attention, norms and per-program overhead (each program's run costs about 2-3 ms beyond its kernels, most of it the Arm CPU waking up: see below). The first three rows ran over a 100 Mbit/s link (the board's `eth1` came up at 100 once; a reboot brought it
back at 1000). Device time per pass varied 169-174 ms between sessions. Transfer per pass then varied 4-55 ms between
runs: the LAN dropped 6-10% of pings to the board, and TCP recovers each loss slowly. GPTQ (`../common/plamo3_gptq.py`, `--qdir`) is
supported but untried: on the CPU it took 8-14 minutes a layer.

### The per-program overhead was the Arm CPU waking up (`../common/board_low_latency.sh`)

Each FastRPC call cost about 2.5 ms more than the DSP's own time (`dsp_us`). A probe of the skel's phases on a one-layer
program put only 0.6 ms of that inside `tg_graph_run`: VTCM/HMX acquire and release, the graph thread, the I/O copies. The
remaining 2.5 ms was outside the DSP code, and it was the board's CPUs leaving deep idle (`cpu-sleep-0-0`, 1.26 ms exit
latency). While a 20 ms program runs, the worker sleeps in the FastRPC ioctl and its CPU goes to deep idle. The cDSP's reply
arrives on the IPCC interrupt (CPU 4), which wakes CPU 4 first and then the worker's CPU. A tiny program (10 us on the DSP)
returns before any CPU sleeps, and its call cost 0.3 ms.

`board_low_latency.sh` (run as root on the board after the worker starts) moves the IPCC interrupt, the NIC's interrupts and
the worker onto one CPU (7), and turns off deep idle on that CPU only. With deep idle off on all eight CPUs the DSP's own time
rose by about 3 ms a pass, so the script keeps it to one. Per pass, from the host (median of 30 passes, 4 programs):

| setup | host per pass | FastRPC beyond `dsp_us` | network and worker |
|---|---|---|---|
| default | 103.4-104.3 ms | 10.9-11.6 ms | 2.2-4.3 ms |
| deep idle off on all CPUs | 99.4-100.0 ms | 3.5-3.7 ms | 2.6-3.7 ms |
| `board_low_latency.sh` (CPU 7) | 98.7-98.8 ms | 3.5-3.6 ms | 2.1-2.2 ms |

The DSP's own time moved between 88 and 93 ms across these runs. It was 90-93 ms with any CPU kept awake and 88-90 ms with
none, so the net gain is about 5 ms a pass, not the full 7.5.

Decoding the same sentence (11 tokens, `--warm --no-spec`), in one session, alternating: 0.098-0.099 s/token with the
script (10.1 tokens/s) against 0.104-0.109 s/token without (9.2-9.6). The 32 sentences of the `--batch` comparison below,
one at a time, went from 7.0 to 8.4 tokens/s (0.117 -> 0.098 s a pass; the 0.117 was an earlier session). Their outputs are
the same tokens, and teacher-forced agreement is unchanged at 45/46 and 28/30. The setting is lost on reboot: run the script
again after each worker start. With the 4 programs under the worker's 512 MB cap, the remaining per-call cost (about 0.9 ms,
3.5 ms a pass) would only shrink with fewer programs.

### Several sentences at once (`--batch`)

A decode pass reads every weight once, whatever its row count, and one sequence fills one row of it. `run_q8b.py --batch N`
decodes N sequences together:
- **Cache slots.** Each sequence owns `cache-len / N` slots of the cache, and the mask keeps the sequences apart.
- **Rows.** A pass gives every decoding sequence one row and fills the rest with prompt tokens of sequences still in their
  prefill.
- **Slot reuse.** A finished sequence's slots go to the next prompt.

The default export needs nothing more: its mask covers the slots after the pass's writes, which the host fills per sequence.
Programs exported with `--split-scores` need `export_q8b.py --batch`, so that the block's own keys take the host's mask
columns, not a constant causal mask, and a row sees no other sequence's rows of the pass.

```sh
export_q8b.py CHECKPOINT blk --chunk 6 --rows 32 --cache-len 2048 --terms 1 --head 1 --batch   # 16 sequences x 128 slots
run_q8b.py CHECKPOINT tghx --host BOARD --rows 32 --cache-len 2048 --batch 16 --batch-file sentences.txt --warm
```

Throughput on 32 short Japanese sentences translated into English (313 output tokens; prompts about 40-60 tokens), warm, gigabit:

| build | sequences at a time | tokens/s | passes | per pass (device) |
|---|---|---|---|---|
| 8 rows, 256 slots (the 0.116 s/token build) | 1 | 7.0 | 379 | 0.117 s (0.101) |
| 32 rows, 2048 slots, `--batch` | 16 | **27.2** | 38 | 0.303 s (0.287) |

The outputs of the two runs are the same tokens for all 32 sentences. One layer's kernels on the board (ms; the rows and
the cache slots both cost):

| rows x slots | kernels | int4 GEMMs | the rest |
|---|---|---|---|
| 8 x 256 | 3.7 | 2.5 | 1.2 |
| 32 x 256 | 7.8 | 3.6 | 4.2 |
| 16 x 2048 | 8.1 | 3.1 | 5.0 |
| 32 x 2048 | 11.3 | 3.5 | 7.8 |
| 32 x 1024 | 20.1 | 3.6 | 16.5 |

The 32 x 1024 build is slow because one of the fork's attention kernels (`r_6_32_4_32_32`) takes 12 ms there. 32 rows cost more
than 16 per pass, but they leave rows for prefill: translation prompts are longer than their outputs.

**One nfcxx program (2026-12-24): 111-121 tokens/s with 64 rows.** `--scatter` programs take `--batch` as they are:

```sh
export_q8b.py CHECKPOINT nb --chunk 24 --rows 64 --cache-len 4224 --head 1 --std --scatter --nbits
../common/compile_nfcxx.rb nb/chunk_00_23.onnx tghx/chunk_00_23.tghx
run_q8b.py CHECKPOINT tghx --host BOARD --rows 64 --cache-len 4224 --scatter --batch 64 --batch-file sentences.txt --warm
```

| rows x slots | texts (client on the board) | at a time | output tokens | tokens/s, prompts included | passes | per pass |
|---|---|---|---|---|---|---|
| 64 x 4224 | 130 sentences (at most 24 new tokens) | 64 | 1947 | **111.0-111.8** | 87 | 0.201 s |
| 64 x 4224 | 128 longer texts (at most 64 new tokens) | 32 | 2772 | **121.1** | 111 | 0.206 s |
| 48 x 3136 | 130 sentences | 48 | 1947 | 107.8-108.2 | 109 | 0.166 s |
| 48 x 3136 | 128 longer texts | 24 | 2770 | 113.7 | 143 | 0.170 s |
| 48 x 3136 | the 32 sentences | 32 | 313 | 83.7 | 23 | 0.163 s |
| 32 x 2048, before the prefetch changes | the 32 sentences | 32 | 313 | **77.1-77.3** | 31 | 0.131 s |
| 32 x 2048, before | 130 sentences | 32 | 1946 | **92.4** | 153 | 0.138 s |
| 32 x 2048, before | 128 longer texts | 16 | 2770 | **93.1** | 208 | 0.143 s |
| 8 x 256 | the 32 sentences one at a time, with draft heads | 1 | 313 | 18.5-18.8 | 228 | 0.073 s |

The 32 sentences' tokens are the same in every row, and 24 of the 130 decoded one at a time gave the same tokens too. Between
row counts one of the 130 sentences and one of the 128 texts differ, each where the two best tokens are within 0.02 of each
other (of about 21) with the same int4 weights in numpy. The tokens
all prompts start with are cached once, in the first sequence's slots: 31 passes instead of 38, 72.5 against 63.2 tokens/s (`--no-share`) on the build before the `ArgMax` below. A prompt and its output must fit in `cache-len / batch`
slots (rounded down to a multiple of 32): 64 at `--batch 64` with 4224 slots, 128 at 32. The slots are not a power of two on
purpose (docs/notes/uop-onnx-dsp.md). With more than 32 rows the caches no longer fit in the DSP's 32-bit address space three
times over, so the first pass sends them as shape `[0, 0]`, which the worker takes as zeros: it needs an
`onnx-remote-hexagon-worker` built from this tree. A sequence whose slots are full stops there. The run right after loading took 5.7 s
instead of 4.1. `ArgMax` reads the head's fp16 logits as they are (it had converted 32 x 107,520 to float32: 4.7 ms a pass).

**fp16 caches (2026-12-25): 131-149 tokens/s.** `compile_nfcxx.rb ... --kv16` keeps the KV caches in fp16, laid out for the
attention kernel. The host may only send them as zeros or empty (`--scatter` programs of `run_q8b.py` do). It needs 512 slots or
more. With the norms' and residual adds' rows prefetched, one layer of 64 x 4224 went from 8.05 to 6.15 ms:

| rows x slots | texts (client on the board) | at a time | tokens/s, prompts included | passes | per pass |
|---|---|---|---|---|---|
| 64 x 4224 | 130 sentences | 64 / 32 | **131.8 / 134.4-135.9** | 87 | 0.165-0.170 s |
| 64 x 4224 | 128 longer texts | 32 | **148.4-149.1** | 111 | 0.167 s |
| 48 x 3136 | the 32 sentences | 28 | **99.2** | 23 | 0.137 s |

The caches' rounding changes hidden states by 1.6e-4 (median, relative). Against the float32-cache build on the same worker, 128 of
the 130 sentences and all 128 longer texts are the same; the prefetches change nothing.

Few texts finish sooner with 48 rows, many with 64, and two programs do not fit the DSP together (1.4 GB of weights each).
`--batch auto` chooses before loading, from the prompts' lengths:

```sh
run_q8b.py CHECKPOINT tghx48,tghx64 --rows 48,64 --cache-len 3136,4224 --scatter --batch auto --batch-file sentences.txt
```

It replays the scheduler for each program and batch, with outputs taken as 0.8 tokens a prompt token (the replay's pass counts equal
the measured ones when given the true lengths). A text whose slots run out before `--max-new` is decoded again with more slots.

Against the float32 checkpoint (greedy, on the host's CPU; `compare_fp32.py ref`, then `score`), the build with int4 weights chooses:

| texts | output tokens that are float32's own choice after the same tokens | whole texts the same | chrF against float32's outputs |
|---|---|---|---|
| 130 sentences | 1816 of 1948 (93.2 %) | 54 | 87.0 |
| 128 longer texts | 2627 of 2772 (94.8 %) | 52 | 88.8 |

Where they differ, the token chosen is a median 0.7-0.8 below float32's best in its logits. 48 and 64 rows, and fp16 and float32
caches, score the same. This says how close the build is to float32, not how good the translations are.

For the fork's programs above, the first run after loading the programs was far slower: 72 s for the same 32 sentences, 1.9 s a pass, nearly all of it
outside the DSP. Not investigated yet; runs after it in the same worker are as above. `test_batch.py` checks the scheduler
and the mask on the host with a stand-in model; it needs no board.

## Xiaomi 12S (V69)

`pfnet/plamo-3-translate-2b` decodes on a Xiaomi 12S (Snapdragon 8+ Gen 1, V69 cDSP). The decoder layers run on the DSP as
six 4-layer programs, each with its KV caches resident on the phone. The host keeps the embedding table, the final norm and
the LM head. Programs are built by the tinygrad fork (`onnxsim/tinygrad`, `examples/dsp_graph_onnx.py`) through
`../common/compile_v69.sh`, and run by `onnx-remote-hexagon-worker` (onnxsim's `tools/onnx-remote`).

```sh
# int4 (group 128) weights, 32-row blocks, 256 cache slots, device-resident caches
export_chunks.py CHECKPOINT blk4st256 --chunk 4 --cache-len 256 --rows 32 --int4 --split qkv:2,gu:8,d:4 --state
compile_blocks.sh blk4st256 tghb4st256           # HMX fp16 GEMMs; needs TINYGRAD_ROOT, HEXAGON_SDK_ROOT, HEXAGON_TOOLCHAIN
run_phone_spec.sh worker/onnx-remote-hexagon-worker CHECKPOINT x tghb4st256 --ids 1,16,... --cache-len 256 --max-new 40 --profile
```

`run_phone_block.py` is the plain one-token-per-pass driver. `run_phone_spec.py` is the faster one:

- **Prompt-lookup speculative decoding.** A pass costs the same whatever the number of real rows, since the device always
  computes all 32. So each pass feeds the next token plus up to 31 drafts: the tokens that followed the latest earlier
  occurrence of the longest matching suffix (4 down to 1 tokens). The longest prefix of drafts that matches the per-row
  greedy choices is accepted, plus a bonus token. The output is exactly plain greedy decoding
  (onnxsim's former `tests/test_axera_plamo3.py::test_speculative_decode_matches_greedy` checked this on a random model). KV rows of rejected
  drafts are masked and later overwritten, so nothing is rolled back. It pays off only when the output repeats earlier text.
  `--no-spec` turns it off.
- **One chained request per pass.** The worker's `run_compiled` takes `a+b+...` and feeds each program's hidden output to
  the next on the phone (onnxsim's `tools/onnx-remote/README.md`). Six requests per pass become one. `--no-chain` turns it off.

## Measured (Xiaomi 12S, 2026-11-10)

| run | s/token | passes | host<->phone transfer per pass |
|---|---|---|---|
| 91-token prompt, greedy (`--no-spec`) | 1.13 | 39 | 0.030 s |
| 91-token prompt, speculative, `--no-chain` | 0.88 | 28 | 0.140 s |
| 91-token prompt, speculative (default) | **0.82** | 28 | 0.031 s |
| 41-token prompt, greedy | 1.10 | 27 | 0.029 s |

All runs emitted identical tokens. Speculative decoding accepted 27 of 35 drafts on the 91-token prompt, which repeats its
own text, and 0 of 8 on the 41-token prompt. Per pass, device time is ~1.10 s (six programs at ~184 ms); the LM head is 0.02-0.03 s.

**Run-to-run drift.** In some runs, one or more programs run at ~240 ms instead of ~184 ms for the whole run. Which programs
and how often changes with the phone's state over time, not with the binaries. Ruled out on the device:
- VTCM refusal: always granted
- physically fragmented or different memory: every page contiguous, the same physical addresses in fast and slow runs
- core clock: 1401 MHz in slow runs too
- the bus-corner vote: it coincided with a fast evening, and the same binaries were slow the next morning

The slow programs' extra time is in the latency-bound kernels. Small HVX loops take 10-100x longer and HMX GEMMs ~4x, while
the int4 weight dequant is unchanged. Compare changes with interleaved A/B runs in one session, not against an earlier day.
