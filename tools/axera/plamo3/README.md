# PLaMo 3 on the AX8850 (int8 and int4 layers, resident KV)

Greedy decode of `pfnet/plamo-3-translate-2b` on the LLM-8850 M.2 card through AXCL. Each of the 24 decoder layers and
the LM head is its own Pulsar2 build (U16 activations, int8 weights, split residual: the massive channel 380 travels as
its own input). The K/V caches stay in device memory for the whole decode; one `axcl_session` plan per token runs the 24
layers and the head.

| step | script | output (under `$PLAMO_AX_WORK`) |
| --- | --- | --- |
| float trajectories for calibration | `traj.py <prompt>` | `traj_<prompt>.npz` |
| Pulsar2 builds | `KV_SPLIT=1 build.py 0 1 ... 23 head` | `builds/out_layer<L>[_kvs]`, `builds/out_head` |
| 32-row, three-core layers | `ROWS=32 NPU_MODE=NPU3 KV_SPLIT=1 build.py 0 1 ... 23` | `builds/out_layer<L>_kvs_r32_npu3` |
| head with draft heads | `HEAD_ROWS=8 NPU_MODE=NPU3 BUILD_MEMORY=18g DRAFT_HEADS=HEADS.npz build.py head` | `builds/out_head_r8_d2_npu3` |
| token choice on the card | `DRAFT_HEADS=HEADS.npz pick.py head_r8_d2_npu3` | `builds/out_argmax_<head>`, `out_top4_<head>` |
| decode with draft trees | `run_tree.py tokyo library train battery` | `tree.json` |
| layers without Pulsar2, 4-bit weights | `joined_layer.py --codes CODES --build-only 32x1024,16x1008 0 1 ... 23` | `joined/layer<L>_r<R>_s<S>_w4.axmodel` |
| decode with them | `run_joined.py tokyo library train battery --four all` | `joined.json` |
| bulk layers: 64 rows, 2048 slots | `PLAMO_CL=2047 ROWS=64 PV_CHUNK=512 CALIB_PER_PROMPT=20 TAG=u16sc2 NPU_MODE=NPU3 KV_SPLIT=1 build.py 0 ... 23` | `builds/out_layer<L>_kvs_r64_c2047_npu3_u16sc2` |
| bulk head and its argmax | `HEAD_ROWS=32 NPU_MODE=NPU3 BUILD_MEMORY=12g TAG=u16mm build.py head`, `pick.py head_r32_npu3_u16mm` | `builds/out_head_r32_npu3_u16mm`, `out_argmax_head_r32_npu3_u16mm` |
| bulk head, 64 rows | `HEAD_ROWS=64 NPU_MODE=NPU3 BUILD_MEMORY=12g TAG=u16mm build.py head`, `pick.py head_r64_npu3_u16mm` | `builds/out_head_r64_npu3_u16mm`, `out_argmax_head_r64_npu3_u16mm` |
| bulk layers: 128 rows (short texts) | the 64-row command with `ROWS=128` | `builds/out_layer<L>_kvs_r128_c2047_npu3_u16sc2` |
| many texts at once | `PLAMO_CL=2047 run_bulk.py --build auto --head head_r64_npu3_u16mm --repeat 16 --alone 4` | `bulk.json` |
| a layer with the cache spread out | `PLAMO_CL=2047 slot_check.py layer0_kvs_r64_c2047_npu3_u16sc2` | |
| decode on the card, one row a pass | `run_card.py tokyo --kvs` | `card_tokyo.json` |
| one layer's time and error per build | `layer_bench.py layer0_kvs layer0_kvs_r32_npu3` | |
| split vs unsplit layer | `kvs_check.py --layer L` | |
| plan timing variants | `plan_profile.py --layers N` | |

`KV_SPLIT=1` (`build_layer_split(kv_split=True)`) gives each layer one cache input per KV head and one `k_new_j` /
`v_new_j` output per head, so the new slot is written straight into the cache buffer by binding the output at offset
`p*HD*4`. Without it every layer needs 8 device-to-device copies per token (~0.24 ms each, ~46 ms/token in all).

`build.py` skips targets that already have `compiled.axmodel` (`REBUILD=1` to force). Measured per layer: the host
process stays at ~1.5 GB anonymous memory however many layers it builds (it drops the float32 weights it read after
each target; before that they piled up at ~440 MB a layer, 6.3 GB after 7 layers), and the Pulsar2 container peaks at
~3.7 GB (capped by `BUILD_MEMORY`, default 8g). Each layer also writes ~1.8 GB of files (calibration tars, float ONNX,
Pulsar2 intermediates). Run builds as memory-capped `systemd-run --user` units; systemd-oomd acts on the pressure of the
whole user session, not on a unit's own cap, so keep other large jobs off the machine while they run.

## Layers without Pulsar2

`run_joined.py` runs the whole model on `joined_layer.py`'s layers, which `program_gen.py` makes from the checkpoint and the
calibration trajectories (about 14 s a layer, no container). The head, argmax and top4 models are still Pulsar2 builds. The four held-out
prompts on 2026-12-27, one model load each, ms per token over all of them:

| layers | layer rows | pass ms | plain | draft tree |
| --- | --- | --- | --- | --- |
| Pulsar2 `kvs_r32_npu3_u16mm` (`run_tree.py`) | 32 | 158 | 155 | 105.2 |
| joined, 8-bit weights | 16 | 141 | 140 | 97.8 |
| joined, 4-bit weights | 16, the prompt 32 | 93 | 90 | 61.3 |

- A draft tree has at most 8 rows, so decoding uses 16-row layers and the prompt 32-row ones. Both have the same grids and share the
  cache buffers. 32-row layers for all passes took 77.8 ms per token (4-bit).
- A layer writes its new K/V to their place in the cache itself. Only when the 416 slots of v that are kept as codes
  are full does the host move them to the part stored by column (100 to 170 ms, `--recent 48` forces it: same tokens).
- Quality: tokyo gives the float model's tokens with all three. 8-bit gives them for library too; train and battery differ
  from it in a few words, as with Pulsar2's layers. With 4-bit weights library, train and battery are other, correct wordings. Four prompts say little:
  a larger comparison has not been done on the card.
- `--codes` takes GPTQ codes, one `<layer>.npz` each (format in `joined_layer.py`). The script that made these is not in this
  repository.

## Rows are almost free, so use them

A layer pass reads the layer's 109 MB of weights whatever it computes. Layer 0 on the card, Tokyo prompt:

| build | exec ms | per row | error vs float (median / max) |
| --- | --- | --- | --- |
| `kvs` (NPU1, 1 row) | 6.65 | 6.65 | 1.70% / 5.1% |
| `kvs_npu3` (NPU3, 1 row) | 5.3-5.9 | 5.3-5.9 | 1.70% / 5.1% |
| `kvs_r32_npu3` (NPU3, 32 rows) | 5.6-5.8 | 0.18 | 1.54% / 3.5% |

One row is 0.4% of the 10.13 TOPS measured on this card with convolutions, 32 rows 12%, while `axcl-smi` shows ~75% in
both cases. So one set of 32-row layers does everything:

- **Prefill** in blocks of 32 positions.
- **Decode** with draft trees (`run_tree.py`): the token just chosen plus up to 7 guesses of two Medusa draft heads
  (`tools/npu-zenpu/plamo3/medusa_train.py`; the runs below used `h_ab_qat.npz`), which run inside the LM head's graph. Rejected
  rows stay in the cache as masked slots, so nothing is copied; a decode ends when fewer than 32 of the 1023 slots are left.

Four held-out prompts (33-52 tokens), one model load, 2026-12-24; both columns use the same layers and head:

| prompt | prefill ms | plain ms/token | draft tree ms/token | tokens per pass | same tokens |
| --- | --- | --- | --- | --- | --- |
| tokyo | 300 | 161.3 | 91.6 | 1.70 | yes, and the float model's |
| library | 295 | 154.9 | 112.3 | 1.39 | yes |
| train | 301 | 160.1 | 106.5 | 1.46 | yes |
| battery | 294 | 154.5 | 102.3 | 1.53 | yes |

Over the four: 1.49 tokens per pass, 104 ms/token (9.6 tok/s). "Same tokens" compares with plain decoding on the card; only
tokyo was compared with the float model. Equality is not guaranteed: layer 0 differs by 0.1-0.3% when context sits in the
block instead of the cache, so a near tie can go either way.

Bigger trees do not pay with these draft heads. The share of positions where head k's r-th guess is the token k + 1 ahead
(float model, the four prompts above, 118 positions; `h_ab_qat.npz`): head 1 38% top 1, 57% top 4; head 2 7% / 23%;
head 3 7% / 13%. Expected tokens per pass of the best tree of each size, chosen and scored on the same positions (so
optimistic): 1.64 for the tree above (1.49 measured on the card), 1.68 for the best 7 nodes, 1.75 for 15 nodes over three
heads (a 16-row head), 1.89 for 31. Faster decoding of one text needs better draft heads, not wider trees.

What a pass costs outside the layers (174 -> 156 ms with these changes):

- Layers are queued (`Plan.queue`, `axclrtEngineExecuteAsync`): 5.3 ms a layer back to back against 6.5 ms with a host round
  trip after each (one layer alone, 100 runs). Execute time per pass 155 -> 146 ms, now 147 ms with 16-bit inputs.
- `pick.py`'s models choose the tokens on the card. The link is PCIe 2.0 x2: reading 8 rows of logits took 6.8 ms.
- A pass's inputs go up in one transfer (0.5 ms each otherwise).

Traps:

- A tensor gets the bit width of the op that reads it, and op types missing from `build.py`'s `OPS` read 8-bit inputs. `Identity`
  (graph outputs), `Silu` (fused) and `MatMul` were missing: logits came in steps of 0.34, so close tokens tied, and K/V were
  8-bit. With them layer 0's median error is 0.70% instead of 1.54%, for 0.4 ms. The table of layer builds above predates this.
- Pulsar2 narrows `position_ids` to int32. Writing int64 works for one row (little endian) and gives every second row
  position 0 with more.
- Builds: with transparent huge pages on (`madvise`), numpy in the container stalled in compaction and a layer took 9-10 min, up
  to 77% of it kernel time. `pulsar2_docker.build` turns them off and keeps freed memory in malloc: 2.5-4.5 min a layer with four
  builds at once. `CONCURRENCY=8` in the container changes nothing.
- A quarter of the calibration samples (`CALIB_PER_PROMPT=12`) doubled layer 0's error (3.2% median, 16.8% max).

## Many texts at once (`run_bulk.py`)

A pass costs about the same for 1 row as for 32, so `run_bulk.py` translates many texts together: each pass gives every
text that is decoding one row and fills the other rows with prompt tokens of texts waiting to start. All texts share one
cache. A pass writes its rows' K/V to consecutive slots, and the mask lets a row see only its own text's slots and rows.
`common.bulk_decode` places the rows:

- The texts that decode together leave their slots interleaved, so a finished text leaves holes of one slot. A pass may
  therefore cover slots in use: the row on such a slot computes again what it holds (its token at its position, seeing
  its text's slots before it), and the cache never needs compacting. Each pass takes the run of slots with the fewest in
  use.
- A text is admitted while the expected sizes of the texts held fit the cache: the prompt plus half of the new tokens it
  may get (as many as the prompt has). The texts held are at different points of their output, so together they hold
  about half of it. If no slot is free, the text admitted last starts again later.
- Every prompt starts with the same 8 tokens (the chat template up to the text). A pass of their own computes them once
  into slots 0-7; every text sees those slots as its first positions and never frees them (`bulk_decode(shared=)`,
  `--no-share` turns it off). The values are the ones each text would compute itself.
- The rows whose next token is wanted take the lowest free rows of the pass, so the head (32 rows) mostly runs once a pass;
  it reads any run of 32 rows, and runs again only when the wanted rows span more. At most 32 texts decode at once.

`bulk.txt`: 32 short sentences (16 Japanese -> English, 16 English -> Japanese; prompts 22-30 tokens, translations about
11), 4 times over, 2026-12-25:

| layers | tokens/s | passes | rows used a pass | ms a pass |
| --- | --- | --- | --- | --- |
| one text at a time (64-row layers) | 4.7 | | 3.0 of 64 | 214 |
| 32 rows, 1024 slots | 58.1 | 148 | 30 of 32 | 164 |
| 64 rows, 2048 slots | 78.8 | 79 | 56 of 64 | 228 |
| the same, wanted rows first (one head run a pass) | **81.0** | 79 | 56 of 64 | 221 |
| the same, the prompts' common start computed once | **105.4** | 64 | 53 of 64 | 210 |

`bulk_long.txt`: 16 paragraphs of 2-3 sentences (prompts 43 tokens on average, translations 33), 4 times over, 64-row
layers: 4.4 tokens/s one at a time, 61.7 with 16 texts decoding at once, **79.9** with 32. A pass then uses 38 of its 64
rows: the 2048-slot cache holds about 23 such texts at once. 4 texts run alone gave the same tokens as in the bulk run;
1 of the 48 later copies (4 at 16 texts at once) differed from its first copy, at a near tie (a comma, できます against
することができます): the rows of a prompt split across passes differently next to different texts.

The shared start, back to back on the 64-row layers (same session, 2026-12-25): short sentences 85.1 -> 105.4 tokens/s
(79 -> 64 passes; a text needs 8 rows fewer of about 35) with all 128 outputs identical; paragraphs 81.1 -> 83.8 (126 -> 121
passes, 59 of 64 outputs identical, the others near ties as between copies). Paragraphs are bound by the cache, not by rows:
a pass uses 36 of 64.

Longer streams (16 times over, 64-row layers, 2026-12-25) run faster, since the start and the end of a run leave rows
empty: 512 short sentences **119.3** tokens/s (224 passes, 61 of 64 rows used, all 480 later copies the same as the first).
256 paragraphs: 102.4 tokens/s with the admission rule "prompt plus as many new tokens" (391 passes, 44 rows used), **117.5**
with "plus half as many" and the head on any run of rows (342 passes, 50 rows used and 7 computed again, 1.2 head runs a
pass, no text started again; 233 of the 256 outputs are the same under both rules, the others near ties as between
copies). Replayed without the card (the recorded tokens through `bulk_decode`), admitting on the prompt alone gives the
same pass count on these texts, and with outputs 1.6 times the prompts the new rule takes as many passes as the old one
(1698 against 1696 for 512 texts, 5 texts started again against 1). A paragraph needs 68 rows, which bounds a pass at 31
tokens; it reaches 25.

Outside the layers' 200 ms a pass spends about 10 ms (`runner_ms_per_pass` in the report): 5-6 ms to upload the 1 MB of
embeddings and mask (2-3 ms of it the file on the VM's share), 1.3 ms to read the 32 tokens back, and about 2 ms for
the command's round trip to the VM. The tokens come back in the plan's reply (`Plan.read(inline=True)`); through a file on
the share the read took 3.5 ms in the runner and 2.6 ms more on the host. The tokens are the same for all 256 texts.

Checks: each of the 96 later copies of a text gave the tokens of its first copy (copies run next to different texts), and
6 texts run alone gave the same tokens as in the bulk run. The 64-row and 32-row runs differ in 2 of 32 texts, both
correct translations (near ties between two quantized builds). `tests/test_axera_plamo3_tree.py` runs the scheduler on a
stand-in model: every text must get its tokens alone, whatever the cache size, rows and texts at once.

Layer 0 at other shapes (exec ms; error median of the prefill blocks, unchanged at 0.7%):

| rows x slots | 32 x 1024 | 32 x 2048 | 32 x 4096 | 64 x 2048 | 128 x 2048 |
| --- | --- | --- | --- | --- | --- |
| ms | 6.2 | 6.4 | 10.0 | 8.1 | 12.6 |

4096 slots cost too much. 128 rows cost 98 us a row and layer against 127 for 64, which pays when the rows fill:

| 16 times over, 2026-12-25 | 64-row layers (`--lanes 32`) | 128-row layers (`--lanes 64`) |
| --- | --- | --- |
| 512 short sentences | 119.3 tokens/s, 224 passes of 212 ms, 61 rows used | **140.6**, 119 passes of 338 ms, 115 rows used |
| 256 paragraphs | **117.5**, 342 passes, 50 rows used | 79.5, 318 passes, 54 rows used and 50 computed again |

Short sentences fill the rows (a text holds about 30 slots, so the cache holds enough of them); all 32 texts give the same
tokens as on the 64-row layers, all 480 later copies the same as the first, 4 texts alone the same. Paragraphs are bound
by the cache, so the wider pass only costs more: use the 64-row layers for them. With 64 texts decoding the 32-row head
runs 1.9 times a pass, about 16 ms a run. A 64-row head (`HEAD_ROWS=64`, `--head head_r64_npu3_u16mm`) costs about as much
a run as the 32-row one (its weights' bandwidth sets it) and runs once: short sentences **146.5** tokens/s (325 ms a pass),
paragraphs on the 64-row layers 118.1, the same tokens as with the 32-row head for all 512 and all 256 texts.

`run_bulk.py --build auto` picks between the two layer sets: it runs the scheduler on a stand-in model (0.8 new tokens
for every prompt token) with each set's pass time and takes the one that finishes sooner (`common.bulk_rows`). 128 or
more short sentences get the 128-row layers, 32 of them or any number of paragraphs the 64-row ones; 512 short sentences
then run as above (145.0 tokens/s, the same tokens). Layer 0's error is 0.68% (0.71% for 64 rows), the same with the cache spread out
(`slot_check.py`). The 24 layers build in 25 minutes, four at a time, and take 34 GB (root-owned `out_*`).

A pass is the weights' bandwidth (109 MB of int8 weights a layer). 4-bit weights would halve it, but `pulsar2 build`
takes no 4-bit weight type: `weight_data_type` in a layer config accepts `S8`, `U8`, `S16`, `FP16` and `BF16`, and rejects
`S4`, `U4`, `INT4`, `S2`, `U2`, `S3`, `U3`, `FP8` and `E4M3` (Pulsar2 7.0). Only `pulsar2 llm_build` has `s4`.

### 4-bit weights through `llm_build` (probed, not taken)

Probe: a 2-layer Qwen3-format checkpoint with PLaMo's layer sizes (hidden 2560, MLP 10240, 16 query / 4 KV heads, random
weights, a 4096-token vocabulary so the post model builds in seconds), `pulsar2 llm_build --weight_type s8` and `s4`,
`--kv_cache_len 1023`, `--prefill_len` 32 / 64 / 128, three cores. One layer on the card (`../tools/bench_shape_group.c`,
fastest of 30-40 runs; `axcl_run_model -g` cannot select a group of these files). The 1-row group reads the 1023-slot
cache; the prefill groups take N rows and no cache:

| rows | s8 (102 MB) | s4 (53 MB) | saved |
| --- | --- | --- | --- |
| 1, with the cache | 4.9-5.1 ms | 3.2-3.3 ms | 35% |
| 32 | 4.8-5.2 | 3.2-3.3 | 34% |
| 64 | 6.1-6.3 | 5.5-6.0 | 4-10% |
| 128 | 12.6 | 11.9 | 5% |

- **Past about 32 rows a pass is compute, not weight bandwidth**, so 4-bit gives the 64-row bulk layers next to nothing.
- **Quality would hold** (float model on a GPU with the weights swapped, bf16 activations, 8-bit head; the 48 texts of
  `bulk.txt` and `bulk_long.txt`, 884 teacher-forced tokens against bf16): 8-bit layers pick the same token at 99.1%,
  GPTQ 4-bit (`plamo3_gptq.py --group 0`, one scale per output channel, the card's grid) 93.2%, the same with eight layers
  in 8-bit 93.9%, 4-bit rounded to nearest 94.2%. 16 to 20 of 48 translations are identical; the others read as paraphrases
  ("rescheduled" / "moved"). 48 texts do not rank the 4-bit variants.
- **Our code can write the weights**: `llm_int4_requant`'s encoder put real PLaMo GPTQ codes (k, v, gate, up, down whole;
  q and o cut to 16 heads) into the probe's s4 layer file. On the card its output is 6-7% (rms) from the numpy model of
  the same codes, as with the compiler's own codes (5.7-6.6%); the K and V rows are within 0.9% and 1.5%.
- **No template for a PLaMo layer, though.** Pulsar2's LLM builders are obfuscated, so a 4-bit linear cannot be compiled
  alone: a template is a whole `llm_build` layer.
  - The Qwen3 builder refuses 24 / 4 heads (`AssertionError`) and takes 16 / 4, 32 / 8 and 32 / 4 (PLaMo would fit 32 / 4
    with two unused query heads per KV head), but its layer has no norm after `o_proj` and after `down_proj`.
  - PLaMo's layer is Gemma 3's, and the Gemma builder (`model_type` `gemma3_text`) fails in Pulsar2 7.0 and 7.0-lite with
    `KeyError: dtype('float64')` in its `build_layer`: on synthetic checkpoints of every head layout and on the real
    `gemma-3-270m-it`, with s4, s8 and bf16 weights. (`hidden_act` and `use_qk_norm` in `config.json` are honored.)
  - `llm_build` layers are one row with the cache or N rows without one: no shape for the draft tree
    (`--last_kv_cache_len` not tried).
- So the best case was one token a pass at about 24 x 3.3 ms plus the head, 85-90 ms a token against 104 with the tree,
  with 6-7% error a layer against 0.7% for the 16-bit layers here. Worth another look when a Pulsar2 release builds Gemma 3.

Traps:

- Pulsar2 7.0 cannot tile the 16-bit attention-times-V MatMul past 32 rows x 1024 slots (`shape=(1, 0, 2048, 128)` in
  the error). `PV_CHUNK=512` builds it as one MatMul per 512 slots, added up.
- Each chunk then gets its own quantization range, and calibration that only fills the front of the cache calibrates the
  other chunks on zeros: what a text holds there is lost (layer 0: 10.7% error with the cache spread out, 1.4% at the
  front; the outputs repeat themselves or turn to noise). `CALIB_SLOTS=scatter`, the default with `PV_CHUNK`, puts each
  sample's cached tokens at random slots (RoPE takes `position_ids`, so the slot does not matter). `slot_check.py`
  compares the two layouts.
- With 64-row blocks, a calibration prompt shorter than 64 tokens gave one sample, at position 0 with nothing cached, so
  attention to cached tokens was calibrated on the long prompt alone: decode error 1.4% instead of 0.7%. Scatter builds
  start a block anywhere in the prompt.
- Pulsar2 writes its `out_*` folders as root: a bad build cannot be deleted or moved away, so rebuild under a new `TAG`.
- The card died twice this session (guest `dmesg`: `device 3: dead!`), once idle, once during a 64-row run. The reload in
  `../vm/README.md` brings it back (the first try timed out each time, the second came up in seconds). It ran at 62-74 C
  under load. Cause unknown.

## One row a pass, one core (Tokyo prompt, 33 prompt tokens, AXCL 3.6.5)

| layout | decode ms/token | of which NPU exec | tok/s |
| --- | --- | --- | --- |
| unsplit KV + copies (earlier session) | ~190 | 139 | ~5.3 |
| `--kvs` (24 layers + head) | 176.0 | 166.6 | 5.68 |

- Split and unsplit layers give bit-identical outputs on the card (`kvs_check.py`, layers 0, 6 and 12 over 33 tokens);
  per-layer plan time 9.0 -> 7.4 ms.
- The decode is weight-bandwidth bound: a 109 MB layer executes in ~6.4 ms (~17 GB/s), the 296 MB head in 13.9 ms.
  Fewer weight bytes would help at up to 32 rows (4-bit, which only `llm_build` offers: probed above, no template for
  PLaMo's layer).
- These int8 builds follow the float greedy output for 5 tokens, then paraphrase ("Tokyo is the capital of Japan and has
  one of the world's largest populations..."); the split layers are not the cause (bit-identical above).
