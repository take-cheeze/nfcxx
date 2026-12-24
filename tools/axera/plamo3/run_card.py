"""Greedy decode of PLaMo 3 on the AX8850 with the K/V caches resident in device buffers: each token is one
axcl_session Plan (24 layer executes with bindings, the head only when logits are needed). The new K/V slots are copied
device-to-device into the caches, or with --kvs bound straight into them as layer outputs. Compares the tokens with the float reference and reports the time per step.

With --build kvs_r32_npu3 (ROWS=32 NPU_MODE=NPU3 builds) the prompt goes through in blocks of 32 positions, and a decode
step is a block with one real row: its padding rows leave K/V in later slots, which the mask hides until they are rewritten.

    AXCL_LXD_VM=axcl-vm python run_card.py [tokyo] [--kvs | --build kvs_r32_npu3 --head head_npu3] [--new 48] [--out WORK/card_<prompt>.json]
"""

import argparse
import json
import os
import re
import time

import numpy as np

import common as K
import axcl_session as A
from axcl_session import Plan

ap = argparse.ArgumentParser()
ap.add_argument("prompt", nargs="?", default="tokyo")
ap.add_argument("--new", type=int, default=48)
ap.add_argument("--out")
ap.add_argument("--kvs", action="store_true", help="the out_layer<L>_kvs builds (per-head caches, no copies)")
ap.add_argument("--build", help="layer build suffix, out_layer<L>_<build>; _r<N> in it is the block size (needs per-head caches)")
ap.add_argument("--head", default="head", help="head build, out_<head>")
ap.add_argument("--no-check", action="store_true", help="skip the float reference decode")
a = ap.parse_args()
if a.kvs and not a.build:
    a.build = "kvs"
a.kvs = bool(a.build)
R = int((re.search(r"_r(\d+)", a.build or "") or [0, 1])[1])

B = os.path.join(K.WORK, "builds")
keep, C, CL, NKV, HD, H = K.keep_mask(), K.C, K.CL, K.NKV, K.HD, K.H
m = K.model()
emb = m.w("model.embed_tokens.weight")
ids = np.load(K.traj_path(a.prompt))["ids"].tolist()
n, V = len(ids), m.c["vocab_size"]


out = {"prompt": a.prompt, "prompt_tokens": n}
with A.AXSession() as s:
    out["health_before"] = A.health_check(s)
    out["build"], out["head"], out["rows"] = a.build, a.head, R
    t0 = time.time()
    suffix = f"_{a.build}" if a.build else ""
    layers = [s.load(os.path.join(B, f"out_layer{L}{suffix}", "compiled.axmodel")) for L in range(m.L)]
    head = s.load(os.path.join(B, f"out_{a.head}", "compiled.axmodel"))
    out["load_secs"] = round(time.time() - t0, 1)
    hid = [(s.buffer(R * (H - 1) * 4), s.buffer(R * 4)) for _ in range(m.L + 1)]  # hid[L] feeds layer L
    pos, mask = s.buffer(R * 4), s.buffer(R * (CL + 1) * 4)
    last = (s.buffer((H - 1) * 4), s.buffer(4))  # the row the head reads
    logits_buf = s.buffer(V * 4)
    setup = Plan(s)
    for L, mod in enumerate(layers):
        setup.bind(mod, "I", "hidden_m", hid[L][0]).bind(mod, "I", "hidden_c", hid[L][1])
        setup.bind(mod, "I", "position_ids", pos).bind(mod, "I", "attn_mask", mask)
        setup.bind(mod, "O", "hidden_m_out", hid[L + 1][0]).bind(mod, "O", "hidden_c_out", hid[L + 1][1])
    setup.bind(head, "I", "hidden_m", last[0]).bind(head, "I", "hidden_c", last[1])
    setup.bind(head, "O", "logits", logits_buf)
    if a.kvs:  # one cache buffer per layer, KV head and K / V; the new slot is bound into it each token
        cache = [[[s.buffer(CL * HD * 4) for _ in range(NKV)] for _ in "kv"] for _ in layers]
        for L, mod in enumerate(layers):
            for t_, name in enumerate("kv"):
                for j in range(NKV):
                    setup.bind(mod, "I", f"past_{name}_{j}", cache[L][t_][j])
    else:  # one [nkv, CL, hd] buffer per layer and K / V; the new slot is copied in per KV head
        bufK = [s.buffer(NKV * CL * HD * 4) for _ in layers]
        bufV = [s.buffer(NKV * CL * HD * 4) for _ in layers]
        kn, vn = s.buffer(NKV * HD * 4), s.buffer(NKV * HD * 4)
        for L, mod in enumerate(layers):
            setup.bind(mod, "I", "past_k", bufK[L]).bind(mod, "I", "past_v", bufV[L])
            setup.bind(mod, "O", "k_new", kn).bind(mod, "O", "v_new", vn)
    s.run_plan(setup)
    st = {"prefill": [0, 0, 0], "decode": [0, 0, 0]}  # exec_us, total_us, steps

    def step(tks, p, want_logits, phase):
        """Tokens ``tks`` (up to R) at positions p ..; the logits are those of the last one."""
        assert len(tks) <= R and p + R <= CL + 1
        plan = Plan(s)
        hh = emb[list(tks) + [tks[-1]] * (R - len(tks))].astype(np.float32)
        plan.write(hid[0][0], hh[:, keep].copy()).write(hid[0][1], hh[:, C : C + 1].copy())
        # Pulsar2 narrows the int64 position_ids to int32
        plan.write(pos, np.arange(p, p + R, dtype=np.int32)).write(mask, K.block_mask(p, R))
        for L, mod in enumerate(layers):
            if a.kvs:
                for t_, name in enumerate("kv"):
                    for j in range(NKV):
                        plan.bind(mod, "O", f"{name}_new_{j}", cache[L][t_][j], p * HD * 4)
            plan.execute(mod)
            if not a.kvs:
                for hi in range(NKV):
                    plan.copy(bufK[L], (hi * CL + p) * HD * 4, kn, hi * HD * 4, HD * 4)
                    plan.copy(bufV[L], (hi * CL + p) * HD * 4, vn, hi * HD * 4, HD * 4)
        key = None
        if want_logits:
            row = len(tks) - 1
            plan.copy(last[0], 0, hid[m.L][0], row * (H - 1) * 4, (H - 1) * 4).copy(last[1], 0, hid[m.L][1], row * 4, 4)
            plan.execute(head)
            key = plan.read(logits_buf, V * 4)
        ex, total = s.run_plan(plan)
        st[phase][0] += ex
        st[phase][1] += total
        st[phase][2] += 1
        return plan.result(key, np.float32, (1, V)) if key else None

    t0 = time.time()
    for p in range(0, n, R):
        logits = step(ids[p : p + R], p, p + R >= n, "prefill")
    t1 = time.time()
    gen = []
    for k in range(a.new):
        nx = int(np.argmax(logits))
        gen.append(nx)
        if nx in K.STOP:
            break
        logits = step([nx], n + k, True, "decode")
    t2 = time.time()
    out["health_after"] = A.health_check(s)
for ph, (ex, total, steps) in st.items():
    if steps:
        out[f"{ph}_steps"] = steps
        out[f"{ph}_exec_ms_per_step"] = round(ex / steps / 1000, 2)
        out[f"{ph}_plan_ms_per_step"] = round(total / steps / 1000, 2)
out["prefill_secs"] = round(t1 - t0, 2)
out["decode_secs"] = round(t2 - t1, 2)
if st["decode"][2]:
    out["decode_wall_ms_per_token"] = round((t2 - t1) / st["decode"][2] * 1000, 1)
    out["decode_tokens_per_s"] = round(st["decode"][2] / (t2 - t1), 2)


def cut(xs):
    return xs[: next((i for i, x in enumerate(xs) if x in K.STOP), len(xs))]


tok = K.tokenizer()
cg = cut(gen)
out["card_text"] = tok.decode(cg)
if not a.no_check:
    ff = cut(K.float_greedy(m, a.prompt, ids, a.new))
    out["float_text"] = tok.decode(ff)
    out["token_matches"] = sum(int(x == y) for x, y in zip(cg, ff))
    out["card_len"], out["float_len"] = len(cg), len(ff)
    out["first_divergence"] = next((i for i, (x, y) in enumerate(zip(cg, ff)) if x != y), None)
path = a.out or os.path.join(K.WORK, f"card_{a.prompt}.json")
json.dump(out, open(path, "w"), ensure_ascii=False, indent=1)
print(json.dumps(out, ensure_ascii=False), flush=True)
