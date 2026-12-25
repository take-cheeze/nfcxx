"""Greedy translation of many texts at once on the AX8850. A layer pass costs about the same for 1 row as for 32 (the
weights' bandwidth sets it), so each pass gives every text that is decoding one row and fills the remaining rows with
prompt tokens of texts still in their prefill.

All texts share one cache; common.bulk_decode places the rows (a pass may cover slots in use, whose rows compute them
again) and the mask lets a row see only its own text. The head reads HR rows at a time, starting at any row, and runs as
often as it takes to cover the rows whose next token is wanted.

Needs layers with R rows (run_tree.py's, ``--build``), a head with R rows or a divisor of R (HEAD_ROWS=32 build.py head)
and its argmax model (pick.py head_r32_npu3_u16mm). Builds with another cache length (PLAMO_CL=2047, ``_c2047`` builds) need PLAMO_CL set.

    AXCL_LXD_VM=axcl-vm python run_bulk.py [--texts bulk.txt] [--lanes 32] [--alone 8]

``--build auto`` (with PLAMO_CL=2047 and a 64-row head) takes the 128-row layers for texts short enough to fill them and
the 64-row layers otherwise (common.bulk_rows).

``--alone N`` first runs the first N texts one at a time (lanes 1) and compares their tokens with the bulk run.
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
ap.add_argument("--texts", default=os.path.join(K.HERE, "bulk.txt"), help="one 'target-language<TAB>text' a line")
ap.add_argument("--limit", type=int, default=0, help="only the first N texts")
ap.add_argument("--repeat", type=int, default=1, help="the texts this many times over (a longer stream, for throughput)")
ap.add_argument("--build", default="kvs_r32_npu3_u16mm", help="'auto': 64-row or 128-row layers, whichever suits the texts")
ap.add_argument("--head", default="head_r32_npu3_u16mm")
ap.add_argument("--lanes", type=int, nargs="+", help="texts decoding at once (default 32); several values: one run each")
ap.add_argument("--alone", type=int, default=0)
ap.add_argument("--new", type=int, default=96)
ap.add_argument("--slots", type=int, default=0, help="let the scheduler use only this many cache slots (a test of slot reuse)")
ap.add_argument("--no-share", action="store_true", help="every text computes the prompts' common start itself")
ap.add_argument("--out", default=os.path.join(K.WORK, "bulk.json"))
a = ap.parse_args()
# --build auto, 2048 slots: rows -> (layers, ms a pass with the 64-row head, texts decoding at once), measured 2026-12-25
AUTO = {64: ("kvs_r64_c2047_npu3_u16sc2", 211, 32), 128: ("kvs_r128_c2047_npu3_u16sc2", 325, 64)}

B = os.path.join(K.WORK, "builds")
keep, C, NKV, HD, H = K.keep_mask(), K.C, K.NKV, K.HD, K.H
m, tok = K.model(), K.tokenizer()
emb = m.w("model.embed_tokens.weight")
lines = [ln.split("\t", 1) for ln in open(a.texts, encoding="utf-8").read().splitlines() if ln.strip()]
lines = (lines[: a.limit] if a.limit else lines) * a.repeat
prompts = [tok(K.render([{"role": "user", "content": text}], lang), add_special_tokens=False)["input_ids"] for lang, text in lines]
SHARED = 0  # the tokens every prompt starts with (the chat template's): computed once, seen by every text
while not a.no_share and all(len(p) > SHARED + 1 and p[SHARED] == prompts[0][SHARED] for p in prompts):
    SHARED += 1
if a.build == "auto":
    assert K.CL == 2047, "--build auto needs PLAMO_CL=2047"
    rows = K.bulk_rows(prompts, {r: v[1:] for r, v in AUTO.items()}, K.CL + 1, a.new, SHARED)
    a.build, a.lanes = AUTO[rows][0], a.lanes or [AUTO[rows][2]]
a.lanes = a.lanes or [32]
R = int(re.search(r"_r(\d+)", a.build)[1])
HR = int(re.search(r"_r(\d+)", a.head)[1])
assert R % HR == 0
assert (f"_c{K.CL}" in a.build) == (K.CL != 1023), f"PLAMO_CL={K.CL} does not match the build {a.build}"
CL, CACHE = K.CL, K.CL + 1 - R  # a pass sees the first CACHE slots
report = {"build": a.build, "head": a.head, "cache_len": CL, "texts": len(prompts), "shared_start": SHARED, "runs": []}

with A.AXSession() as s:
    report["health_before"] = A.health_check(s)
    t0 = time.time()
    layers = [s.load(os.path.join(B, f"out_layer{L}_{a.build}", "compiled.axmodel")) for L in range(m.L)]
    head = s.load(os.path.join(B, f"out_{a.head}", "compiled.axmodel"))
    argmax = s.load(os.path.join(B, f"out_argmax_{a.head}", "compiled.axmodel"))
    report["load_secs"] = round(time.time() - t0, 1)
    hid = [(s.buffer(R * (H - 1) * 4), s.buffer(R * 4)) for _ in range(m.L + 1)]
    parts, size = {}, 0
    for key, count in (("hidden_m", R * (H - 1)), ("hidden_c", R), ("position_ids", R), ("attn_mask", R * (CL + 1))):
        parts[key], size = size, (size + count * 4 + 4095) // 4096 * 4096
    up, image = s.buffer(size), np.zeros(size, np.uint8)
    view = {key: image[off:] for key, off in parts.items()}
    best, logits = s.buffer(HR * 4), s.buffer(HR * m.c["vocab_size"] * 4)
    cache = [[[s.buffer(CL * HD * 4) for _ in range(NKV)] for _ in "kv"] for _ in layers]
    setup = Plan(s)
    for L, mod in enumerate(layers):
        for i, key in enumerate(("hidden_m", "hidden_c")):
            setup.bind(mod, "I", key, *((hid[L][i], 0) if L else (up, parts[key])))
        for key in ("position_ids", "attn_mask"):
            setup.bind(mod, "I", key, up, parts[key])
        setup.bind(mod, "O", "hidden_m_out", hid[L + 1][0]).bind(mod, "O", "hidden_c_out", hid[L + 1][1])
        for t_, name in enumerate("kv"):
            for j in range(NKV):
                setup.bind(mod, "I", f"past_{name}_{j}", cache[L][t_][j])
    setup.bind(head, "O", "logits", logits)
    setup.bind(argmax, "I", "logits", logits).bind(argmax, "O", 0, best)
    s.run_plan(setup)

    def step(spec, want, base):
        """One pass (common.bulk_decode): returns {row: greedy token} for the rows in ``want``. The head reads HR rows at a
        time, from any row on: it runs once for every run of HR rows needed to cover the wanted rows."""
        x = emb[[row[0] if row else 0 for row in spec]].astype(np.float32)
        pos = np.array([row[1] if row else 0 for row in spec], np.int32)
        mk = np.full((R, CL + 1), -30.0, np.float32)
        for r, row in enumerate(spec):
            if row is None:
                mk[r, CACHE + r] = 0.0
            else:
                mk[r, row[3]] = 0.0
                mk[r, [CACHE + b for b in row[4]]] = 0.0
        for key, v in (("hidden_m", x[:, keep]), ("hidden_c", x[:, C]), ("position_ids", pos), ("attn_mask", mk)):
            view[key][: v.nbytes] = np.ascontiguousarray(v).reshape(-1).view(np.uint8)
        plan = Plan(s).write(up, image)
        for L, mod in enumerate(layers):
            for t_, name in enumerate("kv"):
                for j in range(NKV):
                    plan.bind(mod, "O", f"{name}_new_{j}", cache[L][t_][j], base * HD * 4)
            plan.queue(mod)
        keys, at = {}, {}  # first row of a head run -> its result; wanted row -> the run that reads it
        for r in want:  # sorted: a run starts at the first wanted row no run covers yet
            g = next(reversed(keys), None)
            if g is None or r >= g + HR:
                g = min(r, R - HR)
                plan.bind(head, "I", "hidden_m", hid[m.L][0], g * (H - 1) * 4).bind(head, "I", "hidden_c", hid[m.L][1], g * 4)
                keys[g] = plan.queue(head).queue(argmax).read(best, HR * 4, inline=True)
            at[r] = g
        exec_us = s.run_plan(plan)[0]
        got = {g: plan.result(k, np.int32) for g, k in keys.items()}
        return {r: int(got[g][r - g]) for r, g in at.items()}, exec_us, len(keys)

    def run(order, lanes):
        t0, us, heads, spent = time.time(), [], [], {}

        def timed(spec, want, base):
            got, exec_us, n = step(spec, want, base)
            us.append(exec_us)
            for k, v in s.plan_us.items():
                spent[k] = spent.get(k, 0) + v
            heads.append(n)
            return got

        outs, st = K.bulk_decode(timed, prompts, order, lanes, R, a.slots or CACHE, a.new, min(SHARED, R))
        dt = time.time() - t0
        made = sum(len(o) for o in outs.values())
        return outs, {"lanes": lanes, "texts": len(order), "new_tokens": made, "secs": round(dt, 2), "tokens_per_s": round(made / dt, 1),
                      **st, "exec_ms_per_pass": round(sum(us) / len(us) / 1000, 1), "heads_per_pass": round(sum(heads) / len(heads), 2), "wall_ms_per_pass": round(dt / len(us) * 1000, 1),
                      "runner_ms_per_pass": {k: round(v / len(us) / 1000, 2) for k, v in spent.items()}}  # fmt: skip

    alone = None
    if a.alone:
        alone, st = run(list(range(a.alone)), 1)
        report["runs"].append(st)
        print(json.dumps(st), flush=True)
    for lanes in a.lanes:
        outs, st = run(list(range(len(prompts))), lanes)
        if alone:
            diff = [i for i in alone if alone[i] != outs[i]]
            st["same_as_alone"] = f"{len(alone) - len(diff)}/{len(alone)}"
            st["differ"] = {i: [tok.decode(alone[i]), tok.decode(outs[i])] for i in diff}
        if a.repeat > 1:  # the copies of a text ran at different times next to different texts
            n = len(lines) // a.repeat
            st["copies_same"] = f"{sum(outs[i] == outs[i % n] for i in range(n, len(lines)))}/{len(lines) - n}"
        report["runs"].append(st)
        print(json.dumps({k: v for k, v in st.items() if k != "differ"}), flush=True)
    report["outputs"] = [{"lang": lang, "text": text, "output": tok.decode(outs[i]), "ids": outs[i]} for i, (lang, text) in enumerate(lines)]
    report["health_after"] = A.health_check(s)
json.dump(report, open(a.out, "w"), ensure_ascii=False, indent=1)
print("health", report["health_before"], report["health_after"], "load_secs", report["load_secs"])
