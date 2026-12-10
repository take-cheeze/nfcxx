"""Where a resident decode step's time goes on the AX8850: the same per-token plan as run_card.py, with parts
removed. Inputs are zeros (the numbers are timing only).

    AXCL_LXD_VM=axcl-vm python plan_profile.py [--steps 20]

variants: full (as run_card.py), no_copy (no K/V slot copies), static (bindings made once: every layer gets its own
hidden in/out buffers, so the per-token plan has no B lines), static_no_copy, exec_only (24 layer executes + head)."""

import argparse
import json
import os

import numpy as np

import common as K
import axcl_session as A
from axcl_session import Plan

ap = argparse.ArgumentParser()
ap.add_argument("--steps", type=int, default=20)
ap.add_argument("--layers", type=int, default=24)
a = ap.parse_args()
B = os.path.join(K.WORK, "builds")
CL, NKV, HD, H, V = K.CL, K.NKV, K.HD, K.H, 107520
NL = a.layers

with A.AXSession() as s:
    layers = [s.load(os.path.join(B, f"out_layer{L}", "compiled.axmodel")) for L in range(NL)]
    head = s.load(os.path.join(B, "out_head", "compiled.axmodel"))
    bufK = [s.buffer(NKV * CL * HD * 4) for _ in layers]
    bufV = [s.buffer(NKV * CL * HD * 4) for _ in layers]
    hid = [(s.buffer((H - 1) * 4), s.buffer(4)) for _ in range(NL + 1)]  # hid[L] feeds layer L
    pos, mask = s.buffer(8), s.buffer((CL + 1) * 4)
    kn, vn = s.buffer(NKV * HD * 4), s.buffer(NKV * HD * 4)
    logits = s.buffer(V * 4)
    zero_h = np.zeros(H - 1, np.float32)

    def bind_layer(plan, L, mod, src, dst):
        plan.bind(mod, "I", "hidden_m", src[0]).bind(mod, "I", "hidden_c", src[1])
        plan.bind(mod, "I", "position_ids", pos).bind(mod, "I", "attn_mask", mask)
        plan.bind(mod, "I", "past_k", bufK[L]).bind(mod, "I", "past_v", bufV[L])
        plan.bind(mod, "O", "hidden_m_out", dst[0]).bind(mod, "O", "hidden_c_out", dst[1])
        plan.bind(mod, "O", "k_new", kn).bind(mod, "O", "v_new", vn)

    # static bindings, made once
    setup = Plan(s)
    for L, mod in enumerate(layers):
        bind_layer(setup, L, mod, hid[L], hid[L + 1])
    setup.bind(head, "I", "hidden_m", hid[NL][0]).bind(head, "I", "hidden_c", hid[NL][1]).bind(head, "O", "logits", logits)
    s.run_plan(setup)

    def plan_for(variant, p):
        plan = Plan(s)
        if variant != "exec_only":
            plan.write(hid[0][0], zero_h).write(hid[0][1], np.zeros(1, np.float32))
            plan.write(pos, np.array([p], np.int64)).write(mask, np.zeros(CL + 1, np.float32))
        for L, mod in enumerate(layers):
            if variant in ("full", "no_copy"):
                bind_layer(plan, L, mod, hid[L], hid[L + 1])
            plan.execute(mod)
            if variant in ("full", "static"):
                for hi in range(NKV):
                    plan.copy(bufK[L], (hi * CL + p) * HD * 4, kn, hi * HD * 4, HD * 4)
                    plan.copy(bufV[L], (hi * CL + p) * HD * 4, vn, hi * HD * 4, HD * 4)
        if variant in ("full", "no_copy"):
            plan.bind(head, "I", "hidden_m", hid[NL][0]).bind(head, "I", "hidden_c", hid[NL][1])
            plan.bind(head, "O", "logits", logits)
        plan.execute(head)
        if variant != "exec_only":
            plan.read(logits, V * 4)
        return plan

    res = {}
    for variant in ("full", "no_copy", "static", "static_no_copy", "exec_only"):
        ex = tot = 0
        for p in range(a.steps + 2):
            e, t = s.run_plan(plan_for(variant, p))
            if p >= 2:  # warm-up
                ex, tot = ex + e, tot + t
        res[variant] = {"exec_ms": round(ex / a.steps / 1000, 2), "plan_ms": round(tot / a.steps / 1000, 2)}
        print(variant, res[variant], flush=True)
    # one layer alone, and the head alone
    for name, mod in (("layer0", layers[0]), ("head", head)):
        ex = tot = 0
        for p in range(a.steps):
            pl = Plan(s)
            pl.execute(mod)
            e, t = s.run_plan(pl)
            ex, tot = ex + e, tot + t
        res[name] = {"exec_ms": round(ex / a.steps / 1000, 3), "plan_ms": round(tot / a.steps / 1000, 3)}
        print(name, res[name], flush=True)
print(json.dumps(res))
