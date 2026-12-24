# PLaMo 3 on the AX8850 (Pulsar2 int8 layers, resident KV)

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

## One row a pass, one core (Tokyo prompt, 33 prompt tokens, AXCL 3.6.5)

| layout | decode ms/token | of which NPU exec | tok/s |
| --- | --- | --- | --- |
| unsplit KV + copies (earlier session) | ~190 | 139 | ~5.3 |
| `--kvs` (24 layers + head) | 176.0 | 166.6 | 5.68 |

- Split and unsplit layers give bit-identical outputs on the card (`kvs_check.py`, layers 0, 6 and 12 over 33 tokens);
  per-layer plan time 9.0 -> 7.4 ms.
- The decode is weight-bandwidth bound: a 109 MB layer executes in ~6.4 ms (~17 GB/s), the 296 MB head in 13.9 ms.
  Fewer weight bytes (4-bit, which only `llm_build` offers) is the remaining large lever.
- These int8 builds follow the float greedy output for 5 tokens, then paraphrase ("Tokyo is the capital of Japan and has
  one of the world's largest populations..."); the split layers are not the cause (bit-identical above).
