"""Pulsar2 builds of the split-residual PLaMo 3 layers (plamo3_onnx.build_layer_split, static 1023-slot cache) and
the split LM head, U16 activations, int8 weights, calibrated on 48 random positions of each calibration prompt.

    python build.py [0 1 ... 23 head]      # WORK/builds/out_<name>/compiled.axmodel; ~1 h for all on 32 cores

EXTRA_LAYER_CONFIGS (JSON) appends Pulsar2 quant layer_configs; IMAGE picks the pulsar2 docker image, BUILD_MEMORY caps
each build's container (default 8g). Targets
already built are skipped unless REBUILD=1."""

import json
import os
import sys
import time

import numpy as np

import common as K
import plamo3_onnx as X
import pulsar2_docker as PD

B = os.path.join(K.WORK, "builds")
# Every op type that must see 16-bit inputs. A tensor gets the width of the op that reads it, and what is not listed is 8-bit:
# Identity names the graph's outputs (the logits, the new K / V slots), Silu is what Mul(x, Sigmoid(x)) is fused to, MatMul is
# attention. Without those three layer 0's error doubles, and the logits come in steps of 0.34, so close tokens tie.
OPS = ["Identity", "Silu", "MatMul", "FullyConnected", "Mul", "Add", "Div", "Sqrt", "ReduceMean", "Sigmoid", "Softmax", "Concat", "Split", "Neg", "Slice"]
EXTRA = json.loads(os.environ.get("EXTRA_LAYER_CONFIGS", "[]"))
IMAGE = os.environ.get("IMAGE", "pulsar2:7.0-lite")
KV_SPLIT = os.environ.get("KV_SPLIT") == "1"  # one cache input / new-slot output per KV head (out_layer<L>_kvs)
NPU_MODE = os.environ.get("NPU_MODE", "NPU1")  # NPU1 / NPU2 / NPU3: how many of the chip's three NPU cores a layer uses
ROWS = int(os.environ.get("ROWS", "1"))  # token positions per pass: 1 = decode, more = a prefill block (out_layer<L>_kvs_r<ROWS>)
CACHE = K.CL + 1 - ROWS  # a block sees the first CACHE slots of the same cache buffers
SUFFIX = ("_kvs" if KV_SPLIT else "") + (f"_r{ROWS}" if ROWS > 1 else "") + (f"_c{K.CL}" if K.CL != 1023 else "") + ("" if NPU_MODE == "NPU1" else "_" + NPU_MODE.lower())
# HEAD_ROWS positions per head run; DRAFT_HEADS=HEADS.npz puts DRAFT_K Medusa draft heads into the head (out_head_r8_d2_npu3)
HEAD_ROWS, DRAFT_HEADS, DRAFT_K = int(os.environ.get("HEAD_ROWS", "1")), os.environ.get("DRAFT_HEADS"), int(os.environ.get("DRAFT_K", "2"))
HEAD = "head" + (f"_r{HEAD_ROWS}" if HEAD_ROWS > 1 else "") + (f"_d{DRAFT_K}" if DRAFT_HEADS else "") + ("" if NPU_MODE == "NPU1" else "_" + NPU_MODE.lower())
PER_PROMPT = int(os.environ.get("CALIB_PER_PROMPT", "48"))  # calibration samples drawn from each prompt; calibration time scales with it
if os.environ.get("TAG"):  # keeps a trial build apart: out_layer<L>..._<TAG>
    SUFFIX, HEAD = f"{SUFFIX}_{os.environ['TAG']}", f"{HEAD}_{os.environ['TAG']}"
PV_CHUNK = int(os.environ.get("PV_CHUNK", "0")) or None  # plamo3_onnx.build_layer_split(pv_chunk=): needed past 32 x 1024
# where a calibration sample's cached tokens sit: "front" (slots 0 .. pos - 1) or "scatter" (random slots across the cache,
# as run_bulk.py leaves them; RoPE takes position_ids, so the slot does not matter). A PV_CHUNK build must scatter: each chunk
# of the cache gets its own quantization range, and chunks no sample reached are calibrated on zeros (all K / V there lost).
SLOTS = os.environ.get("CALIB_SLOTS", "scatter" if PV_CHUNK else "front")
MEMORY = os.environ.get("BUILD_MEMORY", "8g")  # docker --memory per build (a layer peaks at ~3.7 GB in the container)
m = K.model()
srcs = [np.load(K.traj_path(n)) for n in K.CALIB]
rng = np.random.RandomState(0)
keep = K.keep_mask()


def config(ds, n):
    cfg = PD._llm_quant_config(ds, n)
    cfg["npu_mode"] = NPU_MODE
    cfg["quant"]["layer_configs"] = [{"op_types": OPS, "data_type": "U16"}] + EXTRA
    return cfg


targets = sys.argv[1:] or [str(i) for i in range(m.L)] + ["head"]
os.makedirs(os.path.join(B, "graphs"), exist_ok=True)
os.makedirs(os.path.join(B, "config"), exist_ok=True)
for tgt in targets:
    t0 = time.time()
    done = HEAD if tgt == "head" else f"layer{tgt}{SUFFIX}"
    if os.path.exists(os.path.join(B, f"out_{done}", "compiled.axmodel")) and not os.environ.get("REBUILD"):
        print(done, "already built", flush=True)  # resumable: a killed run picks up where it stopped
        continue
    if tgt == "head":
        name, onnx_rel = HEAD, f"graphs/{HEAD}_split.onnx"
        X.build_head_split(m, os.path.join(B, onnx_rel), external=True, massive=K.C, rows=HEAD_ROWS,
                           drafts=K.draft_heads(DRAFT_HEADS, DRAFT_K) if DRAFT_HEADS else None)
        S = {"hidden_m": [], "hidden_c": []}
        for s_ in srcs:
            for pos in sorted(rng.choice(len(s_["ids"]), size=min(PER_PROMPT, len(s_["ids"])), replace=False)):
                ho = s_[f"h_out{m.L - 1}"][np.minimum(np.arange(pos, pos + HEAD_ROWS), len(s_["ids"]) - 1)]
                S["hidden_m"].append(ho[:, keep].copy())
                S["hidden_c"].append(ho[:, K.C : K.C + 1].copy())
    else:
        L = int(tgt)
        name = f"layer{L}{SUFFIX}"
        onnx_rel = f"graphs/{name}.onnx"
        X.build_layer_split(m, L, os.path.join(B, onnx_rel), cache_len=CACHE, massive=K.C, kv_split=KV_SPLIT, rows=ROWS,
                            pv_chunk=PV_CHUNK)
        kv_names = [f"past_{t}_{j}" for t in "kv" for j in range(K.NKV)] if KV_SPLIT else ["past_k", "past_v"]
        S = {k: [] for k in ("hidden_m", "hidden_c", "position_ids", *kv_names, "attn_mask")}
        for s_ in srcs:
            T = len(s_["ids"])
            # the first position of each sample block; a prompt shorter than a block is padded with masked rows
            # with SLOTS == "scatter" (bulk builds) a block may start anywhere in the prompt, its rows past the end repeating the
            # last token: otherwise a prompt shorter than a block gives one sample, at position 0 with nothing cached, and
            # attention to cached tokens is calibrated on the long prompt alone (64-row layers: twice the decode error)
            starts = range(1, T) if SLOTS == "scatter" else range(max(1, T - ROWS + 1))
            for pos in sorted(rng.choice(len(starts), size=min(PER_PROMPT, len(starts)), replace=False)):
                pk = np.zeros((K.NKV, CACHE, K.HD), np.float32)
                pv = np.zeros((K.NKV, CACHE, K.HD), np.float32)
                at = np.sort(rng.choice(CACHE, size=pos, replace=False)) if SLOTS == "scatter" else np.arange(pos)
                pk[:, at] = s_[f"k{L}"][:, :pos]
                pv[:, at] = s_[f"v{L}"][:, :pos]
                rows = np.minimum(np.arange(pos, pos + ROWS), T - 1)
                hin = s_[f"h_in{L}"][rows]
                S["hidden_m"].append(hin[:, keep].copy())
                S["hidden_c"].append(hin[:, K.C : K.C + 1].copy())
                S["position_ids"].append(rows.astype(np.int64) if SLOTS == "scatter" else np.arange(pos, pos + ROWS, dtype=np.int64))
                if KV_SPLIT:
                    for j in range(K.NKV):
                        S[f"past_k_{j}"].append(pk[j : j + 1].copy())
                        S[f"past_v_{j}"].append(pv[j : j + 1].copy())
                else:
                    S["past_k"].append(pk)
                    S["past_v"].append(pv)
                mk = K.block_mask(int(pos), ROWS)
                if SLOTS == "scatter":
                    mk[:, :CACHE] = -30.0
                    mk[:, at] = 0.0
                S["attn_mask"].append(mk)
    calib = os.path.join(B, f"calib_{name}")
    os.makedirs(calib, exist_ok=True)
    ds = {}
    for k, arrs in S.items():
        PD.make_numpy_calibration_tar(os.path.join(calib, f"{k}.tar"), arrs)
        ds[k] = f"./calib_{name}/{k}.tar"
    json.dump(config(ds, len(S["hidden_m"])), open(os.path.join(B, f"config/{name}.json"), "w"), indent=1)
    r = PD.build(B, onnx_rel, f"out_{name}", config_path=f"config/{name}.json", timeout=5400, image=IMAGE, memory=MEMORY)
    m._cache.clear()  # the reference keeps every weight it reads as float32: ~440 MB a layer otherwise kept for the run
    print(name, "success", r.success, "secs", round(time.time() - t0), (r.error or "")[-500:], flush=True)
print("ALL_DONE", flush=True)
