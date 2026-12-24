"""Greedy decode of PLaMo 3 on the AX8850 with draft trees: a layer pass costs the same for 1 row as for 32 (the weights'
bandwidth sets it), so each pass feeds the token just chosen and a tree of the draft heads' guesses after it, and keeps
the path that matches the model's own choices. The output is plain greedy decoding's up to rounding:
a quantized layer's numbers differ slightly when a token's context sits in the block instead of the cache, so a near tie can
go either way.

Needs ROWS=32 KV_SPLIT=1 layer builds, a head with draft heads (HEAD_ROWS=8 DRAFT_HEADS=HEADS.npz build.py head) and pick.py.
A pass writes its rows' K/V to consecutive slots; the next pass starts after the last row kept, and rejected rows before it
stay behind as slots the mask hides, so nothing is copied. The layers are queued on the card back to back, and pick.py's two
small models choose the tokens there, so no logits cross the PCIe link. Every prompt runs with and without drafts, on one model load.

    AXCL_LXD_VM=axcl-vm python run_tree.py tokyo library train battery [--build kvs_r32_npu3 --head head_r8_d2_npu3]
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
ap.add_argument("prompts", nargs="*", default=["tokyo"])
ap.add_argument("--build", default="kvs_r32_npu3")
ap.add_argument("--head", default="head_r8_d2_npu3")
ap.add_argument("--new", type=int, default=96)
ap.add_argument("--out", default=os.path.join(K.WORK, "tree.json"))
a = ap.parse_args()
R = int(re.search(r"_r(\d+)", a.build)[1])
HR, DK = (int(re.search(rf"_{x}(\d+)", a.head)[1]) for x in "rd")

B = os.path.join(K.WORK, "builds")
keep, C, CL, NKV, HD, H = K.keep_mask(), K.C, K.CL, K.NKV, K.HD, K.H
m, tok = K.model(), K.tokenizer()
emb = m.w("model.embed_tokens.weight")
V = m.c["vocab_size"]
report = {"build": a.build, "head": a.head, "runs": []}

with A.AXSession() as s:
    report["health_before"] = A.health_check(s)
    t0 = time.time()
    layers = [s.load(os.path.join(B, f"out_layer{L}_{a.build}", "compiled.axmodel")) for L in range(m.L)]
    head = s.load(os.path.join(B, f"out_{a.head}", "compiled.axmodel"))
    argmax = s.load(os.path.join(B, f"out_argmax_{a.head}", "compiled.axmodel"))
    top4 = s.load(os.path.join(B, f"out_top4_{a.head}", "compiled.axmodel"))
    report["load_secs"] = round(time.time() - t0, 1)
    hid = [(s.buffer(R * (H - 1) * 4), s.buffer(R * 4)) for _ in range(m.L + 1)]  # hid[L] feeds layer L
    # the inputs of a pass, in one buffer so that they go up in one transfer
    parts, size = {}, 0
    for key, count in (("hidden_m", R * (H - 1)), ("hidden_c", R), ("position_ids", R), ("attn_mask", R * (CL + 1))):
        parts[key], size = size, (size + count * 4 + 4095) // 4096 * 4096
    up, image = s.buffer(size), np.zeros(size, np.uint8)
    view = {key: image[off:] for key, off in parts.items()}
    best, vals, best4 = s.buffer(HR * (1 + DK) * 4), s.buffer(DK * 16), s.buffer(DK * 16)
    logits = s.buffer(HR * (1 + DK) * V * 4)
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
    setup.bind(head, "O", "logits", logits).bind(argmax, "I", "logits", logits).bind(argmax, "O", 0, best)
    setup.bind(top4, "O", "vals", vals).bind(top4, "O", "best", best4)
    s.run_plan(setup)
    exec_us = head_row = 0

    def step(tokens, parents, positions, base, seen, first, count):
        """One pass: row r feeds tokens[r] at positions[r] into slot base + r. Returns the greedy choice after rows
        first .. first + count - 1 (count 0: a prompt block whose logits nobody needs)."""
        global exec_us, head_row
        n = len(tokens)
        assert n <= R and base + R <= CL and count <= HR
        plan = Plan(s)
        pad = R - n
        x = emb[list(tokens) + [tokens[-1]] * pad].astype(np.float32)
        for key, v in (("hidden_m", x[:, keep]), ("hidden_c", x[:, C]), ("attn_mask", K.tree_mask(seen, parents, R)),
                       ("position_ids", np.array(list(positions) + [positions[-1]] * pad, np.int32))):  # fmt: skip
            view[key][: v.nbytes] = np.ascontiguousarray(v).reshape(-1).view(np.uint8)
        plan.write(up, image)
        for L, mod in enumerate(layers):
            for t_, name in enumerate("kv"):
                for j in range(NKV):
                    plan.bind(mod, "O", f"{name}_new_{j}", cache[L][t_][j], base * HD * 4)
            plan.queue(mod)
        if count:
            assert first + HR <= R or count == 1
            row0 = min(first, R - HR)  # the head reads HR rows of the last layer's output in place
            plan.bind(head, "I", "hidden_m", hid[m.L][0], row0 * (H - 1) * 4).bind(head, "I", "hidden_c", hid[m.L][1], row0 * 4)
            plan.queue(head).queue(argmax)
            key = plan.read(best, HR * 4)
            head_row = first - row0
        exec_us += s.run_plan(plan)[0]
        return plan.result(key, np.int32)[head_row : head_row + count].tolist() if count else None

    def guesses(row):
        """[DK, 4] best tokens of each draft head after row ``row`` of those the last pass chose for."""
        plan = Plan(s)
        for k in range(DK):
            plan.bind(top4, "I", f"row_{k}", logits, (HR * (k + 1) + head_row + row) * V * 4)
        key = plan.queue(top4).read(best4, DK * 16)
        s.run_plan(plan)
        return plan.result(key, np.int32, (DK, 4))

    def generate(ids, drafts):
        global exec_us
        exec_us, t0 = 0, time.time()
        n = len(ids)
        for p in range(0, n, R):
            blk = ids[p : p + R]
            want = p + R >= n
            choice = step(blk, list(range(-1, len(blk) - 1)), range(p, p + len(blk)), p, list(range(p)), len(blk) - 1, int(want))
        g = guesses(0) if drafts else None
        t1, prefill_us, exec_us = time.time(), exec_us, 0
        out, seen, base, at, passes = [choice[0]], list(range(n)), n, n, 0
        while out[-1] not in K.STOP and len(out) < a.new and base + R <= CL:
            tokens, parents = K.draft_tree(g, min(HR, a.new - len(out)) - 1) if drafts else ([], [])
            tokens, parents = [out[-1]] + tokens, [-1] + parents
            depth = []
            for q in parents:
                depth.append(0 if q < 0 else depth[q] + 1)
            choice = step(tokens, parents, [at + d for d in depth], base, seen, 0, len(tokens))
            passes += 1
            kept = []
            for r in K.accept(tokens, parents, choice):
                kept.append(r)
                out.append(choice[r])
                if out[-1] in K.STOP:
                    break
            seen += [base + r for r in kept]
            base, at = base + kept[-1] + 1, at + len(kept)
            if drafts and out[-1] not in K.STOP:
                g = guesses(kept[-1])
        t2 = time.time()
        made = len(out) - 1  # the first token comes from the prefill
        return out, {
            "drafts": drafts, "new_tokens": len(out), "passes": passes, "tokens_per_pass": round(made / max(passes, 1), 2),
            "prefill_ms": round((t1 - t0) * 1000), "prefill_exec_ms": round(prefill_us / 1000), "exec_ms_per_pass": round(exec_us / max(passes, 1) / 1000, 1),
            "wall_ms_per_pass": round((t2 - t1) / max(passes, 1) * 1000, 1), "ms_per_token": round((t2 - t1) / max(made, 1) * 1000, 1),
            "tokens_per_s": round(made / (t2 - t1), 2),
        }  # fmt: skip

    for name in a.prompts:
        ids = K.prompt_ids(tok, name)
        plain, r0 = generate(ids, False)
        tree, r1 = generate(ids, True)
        same = next((i for i, (x, y) in enumerate(zip(plain, tree)) if x != y), None if len(plain) == len(tree) else min(len(plain), len(tree)))
        run = {"prompt": name, "prompt_tokens": len(ids), "plain": r0, "tree": r1, "first_difference": same,
               "text": tok.decode(tree), "ids_plain": plain, "ids_tree": tree}  # fmt: skip
        if same is not None:
            run["text_plain"] = tok.decode(plain)
        report["runs"].append(run)
        print(json.dumps({k: v for k, v in run.items() if not k.startswith("ids")}, ensure_ascii=False), flush=True)
    report["health_after"] = A.health_check(s)
json.dump(report, open(a.out, "w"), ensure_ascii=False, indent=1)
print("health", report["health_before"], report["health_after"], "load_secs", report["load_secs"])
