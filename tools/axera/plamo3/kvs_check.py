"""One layer on the AX8850 over a held-out prompt, two ways: out_layer<L> with the K/V slot copies (run_card.py's
plan) and out_layer<L>_kvs with each new K / V slot bound straight into its per-head cache buffer at slot p.
Reports both layers' error against the float trajectory, their difference, and the plan time per token.

    python kvs_check.py [--layer 0] [--prompt tokyo]"""

import argparse
import json
import os

import numpy as np

import common as K
import axcl_session as A
from axcl_session import Plan

ap = argparse.ArgumentParser()
ap.add_argument("--layer", type=int, default=0)
ap.add_argument("--prompt", default="tokyo")
a = ap.parse_args()
B = os.path.join(K.WORK, "builds")
CL, NKV, HD, H, C = K.CL, K.NKV, K.HD, K.H, K.C
keep = K.keep_mask()
t = np.load(K.traj_path(a.prompt))
L, n = a.layer, len(t["ids"])


def rel(x, y):
    return float(np.linalg.norm(x - y) / np.linalg.norm(y))


with A.AXSession() as s:
    ref = s.load(os.path.join(B, f"out_layer{L}", "compiled.axmodel"))
    kvs = s.load(os.path.join(B, f"out_layer{L}_kvs", "compiled.axmodel"))
    hin = (s.buffer((H - 1) * 4), s.buffer(4))
    pos, mask = s.buffer(8), s.buffer((CL + 1) * 4)
    out_r = (s.buffer((H - 1) * 4), s.buffer(4))
    out_s = (s.buffer((H - 1) * 4), s.buffer(4))
    bufK, bufV = s.buffer(NKV * CL * HD * 4), s.buffer(NKV * CL * HD * 4)
    kn, vn = s.buffer(NKV * HD * 4), s.buffer(NKV * HD * 4)
    hK = [s.buffer(CL * HD * 4) for _ in range(NKV)]
    hV = [s.buffer(CL * HD * 4) for _ in range(NKV)]
    setup = Plan(s)
    for mod, out in ((ref, out_r), (kvs, out_s)):
        setup.bind(mod, "I", "hidden_m", hin[0]).bind(mod, "I", "hidden_c", hin[1])
        setup.bind(mod, "I", "position_ids", pos).bind(mod, "I", "attn_mask", mask)
        setup.bind(mod, "O", "hidden_m_out", out[0]).bind(mod, "O", "hidden_c_out", out[1])
    setup.bind(ref, "I", "past_k", bufK).bind(ref, "I", "past_v", bufV)
    setup.bind(ref, "O", "k_new", kn).bind(ref, "O", "v_new", vn)
    for j in range(NKV):
        setup.bind(kvs, "I", f"past_k_{j}", hK[j]).bind(kvs, "I", f"past_v_{j}", hV[j])
    s.run_plan(setup)
    err_r, err_s, diff, tr, ts = [], [], [], [], []
    for p in range(n):
        x = t[f"h_in{L}"][p]
        mk = np.full((CL + 1,), -30.0, np.float32)
        mk[:p] = 0.0
        mk[CL] = 0.0
        pw = Plan(s)
        pw.write(hin[0], x[keep].copy()).write(hin[1], x[C : C + 1].copy())
        pw.write(pos, np.array([p], np.int64)).write(mask, mk)
        s.run_plan(pw)
        pr = Plan(s)
        pr.execute(ref)
        for hi in range(NKV):
            pr.copy(bufK, (hi * CL + p) * HD * 4, kn, hi * HD * 4, HD * 4)
            pr.copy(bufV, (hi * CL + p) * HD * 4, vn, hi * HD * 4, HD * 4)
        kr = (pr.read(out_r[0], (H - 1) * 4), pr.read(out_r[1], 4))
        tr.append(s.run_plan(pr)[1])
        ps = Plan(s)
        for j in range(NKV):
            ps.bind(kvs, "O", f"k_new_{j}", hK[j], p * HD * 4).bind(kvs, "O", f"v_new_{j}", hV[j], p * HD * 4)
        ps.execute(kvs)
        ks = (ps.read(out_s[0], (H - 1) * 4), ps.read(out_s[1], 4))
        ts.append(s.run_plan(ps)[1])
        want = t[f"h_out{L}"][p]
        got = {}
        for tag, pl, kk in (("r", pr, kr), ("s", ps, ks)):
            m_ = pl.result(kk[0], np.float32)
            c_ = pl.result(kk[1], np.float32)
            got[tag] = np.concatenate([m_[:C], c_, m_[C:]])
        err_r.append(rel(got["r"], want))
        err_s.append(rel(got["s"], want))
        diff.append(rel(got["s"], got["r"]))
res = {
    "layer": L, "tokens": n,
    "ref_err_max": round(max(err_r), 4), "kvs_err_max": round(max(err_s), 4), "kvs_vs_ref_max": round(max(diff), 4),
    "ref_plan_ms": round(np.median(tr) / 1000, 3), "kvs_plan_ms": round(np.median(ts) / 1000, 3),
}
print(json.dumps(res), flush=True)
