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
OPS = ["FullyConnected", "Mul", "Add", "Div", "Sqrt", "ReduceMean", "Sigmoid", "Softmax", "Concat", "Split", "Neg", "Slice"]
EXTRA = json.loads(os.environ.get("EXTRA_LAYER_CONFIGS", "[]"))
IMAGE = os.environ.get("IMAGE", "pulsar2:7.0-lite")
KV_SPLIT = os.environ.get("KV_SPLIT") == "1"  # one cache input / new-slot output per KV head (out_layer<L>_kvs)
MEMORY = os.environ.get("BUILD_MEMORY", "8g")  # docker --memory per build (a layer peaks at ~3.7 GB in the container)
m = K.model()
srcs = [np.load(K.traj_path(n)) for n in K.CALIB]
rng = np.random.RandomState(0)
keep = K.keep_mask()


def config(ds, n):
    cfg = PD._llm_quant_config(ds, n)
    cfg["quant"]["layer_configs"] = [{"op_types": OPS, "data_type": "U16"}] + EXTRA
    return cfg


targets = sys.argv[1:] or [str(i) for i in range(m.L)] + ["head"]
os.makedirs(os.path.join(B, "graphs"), exist_ok=True)
os.makedirs(os.path.join(B, "config"), exist_ok=True)
for tgt in targets:
    t0 = time.time()
    done = "head" if tgt == "head" else (f"layer{tgt}_kvs" if KV_SPLIT else f"layer{tgt}")
    if os.path.exists(os.path.join(B, f"out_{done}", "compiled.axmodel")) and not os.environ.get("REBUILD"):
        print(done, "already built", flush=True)  # resumable: a killed run picks up where it stopped
        continue
    if tgt == "head":
        name, onnx_rel = "head", "graphs/head_split.onnx"
        X.build_head_split(m, os.path.join(B, onnx_rel), external=True, massive=K.C)
        S = {"hidden_m": [], "hidden_c": []}
        for s_ in srcs:
            for pos in sorted(rng.choice(len(s_["ids"]), size=min(48, len(s_["ids"])), replace=False)):
                ho = s_[f"h_out{m.L - 1}"][pos]
                S["hidden_m"].append(ho[None, keep].copy())
                S["hidden_c"].append(ho[None, K.C : K.C + 1].copy())
    else:
        L = int(tgt)
        name = f"layer{L}_kvs" if KV_SPLIT else f"layer{L}"
        onnx_rel = f"graphs/{name}.onnx"
        X.build_layer_split(m, L, os.path.join(B, onnx_rel), cache_len=K.CL, massive=K.C, kv_split=KV_SPLIT)
        kv_names = [f"past_{t}_{j}" for t in "kv" for j in range(K.NKV)] if KV_SPLIT else ["past_k", "past_v"]
        S = {k: [] for k in ("hidden_m", "hidden_c", "position_ids", *kv_names, "attn_mask")}
        for s_ in srcs:
            for pos in sorted(rng.choice(len(s_["ids"]), size=min(48, len(s_["ids"])), replace=False)):
                pk = np.zeros((K.NKV, K.CL, K.HD), np.float32)
                pv = np.zeros((K.NKV, K.CL, K.HD), np.float32)
                pk[:, :pos] = s_[f"k{L}"][:, :pos]
                pv[:, :pos] = s_[f"v{L}"][:, :pos]
                mask = np.full((1, K.CL + 1), -30.0, np.float32)
                mask[0, :pos] = 0.0
                mask[0, K.CL] = 0.0
                hin = s_[f"h_in{L}"][pos]
                S["hidden_m"].append(hin[None, keep].copy())
                S["hidden_c"].append(hin[None, K.C : K.C + 1].copy())
                S["position_ids"].append(np.array([pos], np.int64))
                if KV_SPLIT:
                    for j in range(K.NKV):
                        S[f"past_k_{j}"].append(pk[j : j + 1].copy())
                        S[f"past_v_{j}"].append(pv[j : j + 1].copy())
                else:
                    S["past_k"].append(pk)
                    S["past_v"].append(pv)
                S["attn_mask"].append(mask)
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
