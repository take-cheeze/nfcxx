"""One layer's error against the float trajectory with the cached tokens at the front of the cache and spread over all of
it, as run_bulk.py leaves them. Each prompt position is one row (repeated over the block) that sees the float K / V of
the positions before it. A layer whose quantization ranges never saw a part of the cache loses what sits there: the
"spread" error is then far above "front" (64-row PV_CHUNK=512 builds calibrated at the front: 1.4% -> 10.7%).

    AXCL_LXD_VM=axcl-vm PLAMO_CL=2047 python slot_check.py layer0_kvs_r64_c2047_npu3_u16sc2 [--prompt tokyo]"""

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
a = ap.parse_args()
CL, NKV, HD, H, C = K.CL, K.NKV, K.HD, K.H, K.C
keep = K.keep_mask()
t = np.load(K.traj_path(a.prompt))
n = len(t["ids"])


def rel(x, y):
    return float(np.linalg.norm(x - y) / np.linalg.norm(y))


with A.AXSession() as s:
    for name in a.names:
        mod = s.load(os.path.join(K.WORK, "builds", f"out_{name}", "compiled.axmodel"))
        L = int(re.match(r"layer(\d+)", name)[1])
        R = int((re.search(r"_r(\d+)", name) or [0, 1])[1])
        CACHE = CL + 1 - R
        hin, out = [(s.buffer(R * (H - 1) * 4), s.buffer(R * 4)) for _ in range(2)]
        pos, mask, junk = s.buffer(R * 4), s.buffer(R * (CL + 1) * 4), s.buffer(R * HD * 4)
        cache = {v: [s.buffer(CL * HD * 4) for _ in range(NKV)] for v in "kv"}
        pl = Plan(s).bind(mod, "I", "hidden_m", hin[0]).bind(mod, "I", "hidden_c", hin[1])
        pl.bind(mod, "I", "position_ids", pos).bind(mod, "I", "attn_mask", mask)
        pl.bind(mod, "O", "hidden_m_out", out[0]).bind(mod, "O", "hidden_c_out", out[1])
        for v in "kv":
            for j in range(NKV):
                pl.bind(mod, "I", f"past_{v}_{j}", cache[v][j]).bind(mod, "O", f"{v}_new_{j}", junk)  # new slots unused
        s.run_plan(pl)
        res = {"build": name}
        for layout, slots in (("front", np.arange(n)), ("spread", np.arange(n) * (CACHE // n))):
            pl = Plan(s)
            for v in "kv":
                for j in range(NKV):
                    img = np.zeros((CL, HD), np.float32)
                    img[slots] = t[f"{v}{L}"][j, :n]
                    pl.write(cache[v][j], img)
            s.run_plan(pl)
            errs = []
            for p in range(1, n):
                x = np.repeat(t[f"h_in{L}"][p : p + 1], R, 0)
                mk = np.full((R, CL + 1), -30.0, np.float32)
                mk[:, slots[:p]] = 0.0
                mk[np.arange(R), CACHE + np.arange(R)] = 0.0
                pl = Plan(s).write(hin[0], x[:, keep].copy()).write(hin[1], x[:, C : C + 1].copy())
                pl.write(pos, np.full(R, p, np.int32)).write(mask, mk).execute(mod)
                km, kc = pl.read(out[0], (H - 1) * 4), pl.read(out[1], 4)
                s.run_plan(pl)
                got = np.zeros(H, np.float32)
                got[keep], got[C] = pl.result(km, np.float32), pl.result(kc, np.float32)[0]
                errs.append(rel(got, t[f"h_out{L}"][p]))
            res[layout] = {"err_median": round(float(np.median(errs)), 4), "err_max": round(max(errs), 4)}
        print(json.dumps(res), flush=True)
        s.unload(mod)
