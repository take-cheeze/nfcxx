# PLaMo 3 Translate 2B on the Hexagon cDSP (onnx-remote, tinygrad-generated HMX programs)

## Radxa Dragon Q8B (SC8280XP, V68)

`export_q8b.py` and `run_q8b.py` use the form `../qwen3` found fastest on the Q8B: group-wise int4 matrices on the fork's
threaded HMX int4 GEMM, the q/k norm and RoPE before the transpose to heads, and few large programs. Two more changes are
specific to PLaMo:

- **8 rows a pass** (`--rows 8`). The GEMMs are bound by reading the weights, so device time does not depend on the rows,
  and prompt-lookup drafts accept nothing on translation. Fewer rows cut the host<->board transfer.
- **248 cache slots, not 256.** Attention spans slots + rows positions. At 264 the fork split the softmax's reductions
  as 3 x 88, and 88 is not a whole number of 32-lane vectors, so max, exp-sum and normalize were scalar code with scalar
  fp16 conversion (about 0.8 ms per layer). At 256 they are 128-wide vector loops, and the copy that padded the scores
  from 264 to 288 columns is gone. Keep slots + rows a multiple of 128.
- **The LM head and the token choice on the DSP** (`--head 1`, in the last program). A pass returns one token id per row
  (`token_out`) instead of the hidden state. A plain `ArgMax` over the 107,520 logits compiles to slow reductions (35 ms in
  the model), so the graph takes it in two levels: `ReduceMax` per block of 128 logits, `ArgMax` over the block maxima,
  `GatherElements` of the winning block, `ArgMax` inside it (0.25 ms).

```sh
export_q8b.py CHECKPOINT blk --chunk 6 --rows 8 --cache-len 248 --terms 1 --head 1   # 4 programs x 6 layers, int4
../qwen3/compile_blocks.sh blk tghx           # TINYGRAD_ROOT, HEXAGON_SDK_ROOT, HEXAGON_TOOLCHAIN (v68 by default)
TOKENIZER_PYTHON=... run_q8b.py CHECKPOINT tghx --host BOARD --rows 8 --cache-len 248 --text "会議は明日の午前十時に始まります。" --target English
run_q8b.py CHECKPOINT tghx --host BOARD --rows 8 --cache-len 248 --warm --eval-ids prompt_and_fp32_output.npy --eval-from PROMPT_LEN   # teacher-forced
```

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
| the same, gigabit link | **0.178** | 0.174 s | 0.004 s |

The prompt takes 1.55 s for 57 tokens. Teacher-forced on the fp32 model's own greedy translations, int4 round to nearest
picks the same token on 45 of 46 (ja->en) and 28 of 30 (en->ja) output steps, with the head on the DSP too. On the device,
about 112 ms is int4 GEMMs at the DDR limit (the head's 12 ms included); the rest is attention, norms and per-program
overhead. The first three rows ran over a 100 Mbit/s link (the board's `eth1` came up at 100 once; a reboot brought it
back at 1000). Device time per pass varied 169-174 ms between sessions. Transfer per pass then varied 4-55 ms between
runs: the LAN dropped 6-10% of pings to the board, and TCP recovers each loss slowly. GPTQ (`../common/plamo3_gptq.py`, `--qdir`) is
supported but untried: on the CPU it took 8-14 minutes a layer.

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
