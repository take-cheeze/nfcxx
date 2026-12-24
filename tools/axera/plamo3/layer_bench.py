"""Per-layer builds side by side on the AX8850: execute time and the error against the float trajectory, over a held-out
prompt. A name is what follows ``out_`` in WORK/builds; ``_r<N>`` builds run the prompt in blocks of N positions.

    AXCL_LXD_VM=axcl-vm python layer_bench.py layer0_kvs layer0_kvs_npu3 layer0_kvs_r32_npu3 [--prompt tokyo]"""

import argparse
import json
import os
import re

import numpy as np

import common as K
import axcl_session as A
from axcl_session import Plan

ap = argparse.ArgumentParser()
ap.add_argument("names", nargs="+")
ap.add_argument("--prompt", default="tokyo")
ap.add_argument("--repeat", type=int, default=20, help="timing-only executes per build")
ap.add_argument("--rows", action="store_true", help="also print the error of every position")
a = ap.parse_args()
CL, NKV, HD, H, C = K.CL, K.NKV, K.HD, K.H, K.C
keep = K.keep_mask()
t = np.load(K.traj_path(a.prompt))
n = len(t["ids"])


def rel(x, y):
    return float(np.linalg.norm(x - y) / np.linalg.norm(y))


with A.AXSession() as s:
    for name in a.names:
        path = os.path.join(K.WORK, "builds", f"out_{name}", "compiled.axmodel")
        mod = s.load(path)
        L = int(re.match(r"layer(\d+)", name)[1])
        R = int((re.search(r"_r(\d+)", name) or [0, 1])[1])
        hin, out = [(s.buffer(R * (H - 1) * 4), s.buffer(R * 4)) for _ in range(2)]
        pos, mask = s.buffer(R * 4), s.buffer(R * (CL + 1) * 4)
        cache = {v: [s.buffer(CL * HD * 4) for _ in range(NKV)] for v in "kv"}
        setup = Plan(s)
        setup.bind(mod, "I", "hidden_m", hin[0]).bind(mod, "I", "hidden_c", hin[1])
        setup.bind(mod, "I", "position_ids", pos).bind(mod, "I", "attn_mask", mask)
        setup.bind(mod, "O", "hidden_m_out", out[0]).bind(mod, "O", "hidden_c_out", out[1])
        for v in "kv":
            for j in range(NKV):
                setup.bind(mod, "I", f"past_{v}_{j}", cache[v][j])
        s.run_plan(setup)
        errs, got = [], np.zeros((n, H), np.float32)
        for p in range(0, n, R):
            rows = np.minimum(np.arange(p, p + R), n - 1)
            x = t[f"h_in{L}"][rows]
            pl = Plan(s)
            pl.write(hin[0], x[:, keep].copy()).write(hin[1], x[:, C : C + 1].copy())
            # Pulsar2 narrows the int64 position_ids to int32
            pl.write(pos, np.arange(p, p + R, dtype=np.int32)).write(mask, K.block_mask(p, R))
            for v in "kv":
                for j in range(NKV):
                    pl.bind(mod, "O", f"{v}_new_{j}", cache[v][j], p * HD * 4)
            pl.execute(mod)
            km, kc = pl.read(out[0], R * (H - 1) * 4), pl.read(out[1], R * 4)
            s.run_plan(pl)
            m = min(R, n - p)
            got[p : p + m, keep] = pl.result(km, np.float32, (R, H - 1))[:m]
            got[p : p + m, C] = pl.result(kc, np.float32, (R,))[:m]
        errs = [rel(got[p], t[f"h_out{L}"][p]) for p in range(n)]
        if a.rows:
            print(name, "per row:", " ".join(f"{e:.3f}" for e in errs), flush=True)
        ex = []
        for _ in range(a.repeat):
            pl = Plan(s)
            pl.execute(mod)
            ex.append(s.run_plan(pl)[0])
        ms = float(np.median(ex)) / 1000
        print(json.dumps({
            "build": name, "mb": round(os.path.getsize(path) / 1e6, 1), "exec_ms": round(ms, 3),
            "exec_ms_per_row": round(ms / R, 3), "err_median": round(float(np.median(errs)), 4), "err_max": round(max(errs), 4),
        }), flush=True)  # fmt: skip
        s.unload(mod)
