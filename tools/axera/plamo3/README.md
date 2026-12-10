# PLaMo 3 on the AX8850 (Pulsar2 int8 layers, resident KV)

Greedy decode of `pfnet/plamo-3-translate-2b` on the LLM-8850 M.2 card through AXCL. Each of the 24 decoder layers and
the LM head is its own Pulsar2 build (U16 activations, int8 weights, split residual: the massive channel 380 travels as
its own input). The K/V caches stay in device memory for the whole decode; one `axcl_session` plan per token runs the 24
layers and the head.

| step | script | output (under `$PLAMO_AX_WORK`) |
| --- | --- | --- |
| float trajectories for calibration | `traj.py <prompt>` | `traj_<prompt>.npz` |
| Pulsar2 builds | `KV_SPLIT=1 build.py 0 1 ... 23 head` | `builds/out_layer<L>[_kvs]`, `builds/out_head` |
| decode on the card | `run_card.py tokyo --kvs` | `card_tokyo.json` |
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

## Measured (Tokyo prompt, 33 prompt tokens, AXCL 3.6.5)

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
