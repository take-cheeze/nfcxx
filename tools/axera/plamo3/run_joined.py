"""Greedy decode of PLaMo 3 on the AX8850 with joined_layer.py's layers, with and without run_tree.py's draft trees. The
layers are built without Pulsar2; the head, argmax and top4 models are run_tree.py's.

A layer takes the cache as the matrix engines read it (program_gen.cache_inputs) and writes its new rows to their place in
it, on the card: k as bytes, v as 16-bit codes in the ``recent`` part. When that part is full, the host moves it to
the ``archive`` part, whose bytes are stored by column. A slot is the same for k, v and the mask, and rejected rows stay
behind as slots that the mask hides. A pass takes the narrowest set of layers that holds its rows: 32 rows for the prompt,
16 for a draft tree. The sets share the cache.

    python joined_layer.py --build-only 32x1024,16x1008 0 1 2 ... 23
    AXCL_LXD_VM=axcl-vm python run_joined.py tokyo library train battery [--four all|0,5,...]
"""

import argparse
import json
import os
import re
import time

import axcl_session as A
import common as K
import joined_layer as J
import matmul_gen as mg
import numpy as np
from axcl_session import Plan

NEVER = -1e4  # a mask value below the grid of every layer, where it becomes the lowest code


class Cache:
    """Which slots of the cache hold what. Slots: ``archive``, then ``recent``, then a pass's own rows."""

    def __init__(self, sh):
        self.size, self.archive = sh.size, sh.slots - sh.last
        self.recent = sh.last - sh.rows
        self.reset()

    def reset(self):
        self.moved = 0  # positions in the archive
        self.base = 0  # of the next pass, in the recent part
        self.seen = []  # slots of the text so far, in order

    def full(self, rows: int) -> bool:
        return self.base + rows > self.recent

    def columns(self, slots) -> np.ndarray:
        """Where v [size, len(slots)] of a head lies among its bytes of the archive."""
        slots, size = np.asarray(slots), self.size
        at = np.zeros((size, len(slots)), np.int64)
        for first, n in mg.segments(self.archive):
            own = (slots >= first) & (slots < first + n)
            at[:, own] = first * size + np.arange(size)[:, None] * n + slots[own] - first
        return at


def main() -> int:
    ap = argparse.ArgumentParser()
    ap.add_argument("prompts", nargs="*", default=["tokyo"])
    ap.add_argument("--rows", default="16,32", help="the widths of the sets of layers")
    ap.add_argument("--past", type=int, default=992, help="slots of the cache")
    ap.add_argument("--four", default="", help="layers with 4-bit weights: all, or their numbers")
    ap.add_argument("--head", default="head_r8_d2_npu3_u16")
    ap.add_argument("--new", type=int, default=96)
    ap.add_argument("--recent", type=int, help="move v to the archive after this many slots (a test)")
    ap.add_argument("--out", default=os.path.join(K.WORK, "joined.json"))
    a = ap.parse_args()
    widths = sorted(int(v) for v in a.rows.split(","))
    R, B, H, C, past = widths[-1], os.path.join(K.WORK, "builds"), K.H, J.LAST, a.past
    HR, DK = (int(re.search(rf"_{x}(\d+)", a.head)[1]) for x in "rd")
    m, tok = K.model(), K.tokenizer()
    sh = J.shape(m, R, past + R)
    if any(J.shape(m, n, past + n).last - n != sh.last - R for n in widths):
        raise ValueError(f"layers of {a.rows} rows do not split a cache of {past} slots alike")
    four = set(range(m.L)) if a.four == "all" else {int(v) for v in a.four.split(",") if v}
    emb, V = m.w("model.embed_tokens.weight")[:, J.ORDER], m.c["vocab_size"]
    size, heads, cache = sh.size, sh.cached, Cache(sh)
    archive = cache.archive
    if a.recent:
        cache.recent = min(cache.recent, a.recent)
    report = {"four": sorted(four), "head": a.head, "runs": []}

    with A.AXSession() as s:
        report["health_before"] = A.health_check(s)
        t0 = time.time()
        layers = {n: [s.load(J.path_of(i, n, past + n, i in four)) for i in range(m.L)] for n in widths}
        head, argmax, top4 = (s.load(os.path.join(B, f"out_{n}{a.head}", "compiled.axmodel")) for n in ("", "argmax_", "top4_"))
        report["load_secs"] = round(time.time() - t0, 1)
        hid = [(s.buffer(R * H * 4), s.buffer(R * 4)) for _ in range(m.L + 1)]
        # the inputs of a pass, in one buffer so that they go up in one transfer
        parts, total = {}, 0
        for key, count in (("x", R * H), ("c", R), ("mask", R * (past + R)), *((f"{n}{f}", R * size) for f in (0, 1) for n in ("cos", "rot"))):
            parts[key], total = total, (total + count * 4 + 4095) // 4096 * 4096
        up, image = s.buffer(total), np.zeros(total, np.uint8)
        best, vals, best4 = s.buffer(HR * (1 + DK) * 4), s.buffer(DK * 16), s.buffer(DK * 16)
        logits = s.buffer(HR * (1 + DK) * V * 4)
        # a layer's output is bound to its place in the cache and is as large as the cache: room past its end
        k_bytes, v_bytes = heads * past * size, heads * (sh.last - R) * size * 2
        kv = [
            {"k_high": s.buffer(2 * k_bytes), "k_low": s.buffer(2 * k_bytes), "v_recent": s.buffer(2 * v_bytes)}
            | ({n: s.buffer(heads * archive * size) for n in ("v_high", "v_low")} if archive else {})
            for _ in range(m.L)
        ]
        planes = np.zeros((m.L, 2, heads, archive * size), np.uint8)  # what the archive holds
        setup = Plan(s)
        for i, mod in ((i, mod) for of in layers.values() for i, mod in enumerate(of)):
            full = int((i + 1) % m.pattern == 0)
            for j, key in enumerate("xc"):
                setup.bind(mod, "I", key, *((hid[i][j], 0) if i else (up, parts[key])))
            setup.bind(mod, "I", "mask", up, parts["mask"])
            for key in ("cos", "rot"):
                setup.bind(mod, "I", key, up, parts[f"{key}{full}"])
            setup.bind(mod, "O", "y", hid[i + 1][0]).bind(mod, "O", "c_y", hid[i + 1][1])
            for key, buf in kv[i].items():
                setup.bind(mod, "I", key, buf)
        setup.bind(head, "O", "logits", logits).bind(argmax, "I", "logits", logits).bind(argmax, "O", 0, best)
        setup.bind(top4, "O", "vals", vals).bind(top4, "O", "best", best4)
        s.run_plan(setup)
        spent = {"exec": 0, "move": 0.0, "moves": 0}

        def move():
            """The seen positions of the recent part to the archive."""
            t0 = time.time()
            old = [x for x in cache.seen if x >= archive]
            new = list(range(cache.moved, cache.moved + len(old)))
            if len(new) + cache.moved > archive:
                raise RuntimeError("the text is longer than the cache")
            plan = Plan(s)
            keys = [plan.read(b["v_recent"], v_bytes) for b in kv]
            runs = np.split(np.arange(len(old)), np.flatnonzero(np.diff(old) != 1) + 1)
            for b in kv:
                for key in ("k_high", "k_low"):
                    for j in range(heads):
                        for r in runs:
                            to, of = ((j * past + v[r[0]]) * size for v in (new, old))
                            plan.copy(b[key], to, b[key], of, len(r) * size)
            s.run_plan(plan)
            at, plan = cache.columns(new), Plan(s)
            for i, (b, key) in enumerate(zip(kv, keys, strict=True)):
                v = plan.result(key, np.int16, (heads, -1, size))[:, np.array(old) - archive].swapaxes(1, 2)
                planes[i, 0][:, at], planes[i, 1][:, at] = (v >> 8).astype(np.uint8), v.astype(np.uint8)
                plan.write(b["v_high"], planes[i, 0]).write(b["v_low"], planes[i, 1])
            s.run_plan(plan)
            cache.seen[len(cache.seen) - len(old) :] = new
            cache.moved, cache.base = cache.moved + len(old), 0
            spent["move"] += time.time() - t0
            spent["moves"] += 1

        def step(tokens, parents, positions, first, count):
            """One pass: row r feeds tokens[r] at positions[r]. Returns the greedy choices after rows first .. first +
            count - 1, and the row of the head's that the first of them has."""
            n = len(tokens)
            rows = next(v for v in widths if v >= n)
            if cache.full(rows):
                move()
            pad = rows - n
            x = emb[list(tokens) + [tokens[-1]] * pad].astype(np.float32)
            c, x[:, C] = x[:, C].copy(), 0
            mask = np.full((rows, past + rows), NEVER, np.float32)
            mask[:n, cache.seen] = 0
            for r in range(rows):
                q = r
                while q >= 0:
                    mask[r, past + q] = 0
                    q = parents[q] if q < n else -1
            turn = {}
            at = np.array(list(positions) + [positions[-1]] * pad)
            for f, inv in enumerate((m.inv_local, m.inv_full)):
                angle, gain = np.outer(at, inv), m.conc if f else 1.0
                sin, cos = np.sin(angle) * gain, np.cos(angle) * gain
                turn |= {f"cos{f}": np.concatenate([cos, cos], 1), f"rot{f}": np.concatenate([-sin, sin], 1)}
            for key, v in ({"x": x, "c": c, "mask": mask} | turn).items():
                v = np.ascontiguousarray(v, np.float32)
                image[parts[key] :][: v.nbytes] = v.reshape(-1).view(np.uint8)
            plan = Plan(s).write(up, image)
            for i, mod in enumerate(layers[rows]):
                for key in ("k_high", "k_low"):
                    plan.bind(mod, "O", key + "_new", kv[i][key], (archive + cache.base) * size)
                plan.bind(mod, "O", "v_new", kv[i]["v_recent"], cache.base * size * 2)
                plan.queue(mod)
            if not count:
                spent["exec"] += s.run_plan(plan)[0]
                return None, 0
            row0 = min(first, rows - HR)  # the head reads HR rows of the last layer's output in place
            plan.bind(head, "I", "hidden_m", hid[m.L][0], row0 * C * 4).bind(head, "I", "hidden_c", hid[m.L][1], row0 * 4)
            plan.queue(head).queue(argmax)
            key = plan.read(best, HR * 4, inline=True)
            spent["exec"] += s.run_plan(plan)[0]
            return plan.result(key, np.int32)[first - row0 :][:count].tolist(), first - row0

        def keep_rows(rows):
            cache.seen += [archive + cache.base + r for r in rows]
            cache.base += rows[-1] + 1

        def guesses(row):
            """[DK, 4] best tokens of each draft head after row ``row`` of the head's last run."""
            plan = Plan(s)
            for k in range(DK):
                plan.bind(top4, "I", f"row_{k}", logits, (HR * (k + 1) + row) * V * 4)
            key = plan.queue(top4).read(best4, DK * 16, inline=True)
            s.run_plan(plan)
            return plan.result(key, np.int32, (DK, 4))

        def generate(ids, drafts):
            cache.reset()
            spent.update(exec=0, move=0.0, moves=0)
            t0, n = time.time(), len(ids)
            for p in range(0, n, R):
                blk = ids[p : p + R]
                choice, row = step(blk, list(range(-1, len(blk) - 1)), range(p, p + len(blk)), len(blk) - 1, int(p + R >= n))
                keep_rows(list(range(len(blk))))
            g = guesses(row) if drafts else None
            t1, before = time.time(), spent["exec"]
            out, at, passes = [choice[0]], n, 0
            while out[-1] not in K.STOP and len(out) < a.new:
                tokens, parents = K.draft_tree(g, min(HR, a.new - len(out)) - 1) if drafts else ([], [])
                tokens, parents = [out[-1]] + tokens, [-1] + parents
                depth = []
                for q in parents:
                    depth.append(0 if q < 0 else depth[q] + 1)
                choice, row = step(tokens, parents, [at + d for d in depth], 0, len(tokens))
                passes, kept = passes + 1, []
                for r in K.accept(tokens, parents, choice):
                    kept.append(r)
                    out.append(choice[r])
                    if out[-1] in K.STOP:
                        break
                keep_rows(kept)
                at += len(kept)
                if drafts and out[-1] not in K.STOP:
                    g = guesses(row + kept[-1])
            t2, made = time.time(), len(out) - 1  # the first token comes from the prefill
            return out, {
                "new_tokens": len(out), "passes": passes, "tokens_per_pass": round(made / max(passes, 1), 2),
                "prefill_ms": round((t1 - t0) * 1000), "moves": spent["moves"], "move_ms": round(spent["move"] * 1000),
                "exec_ms_per_pass": round((spent["exec"] - before) / max(passes, 1) / 1000, 1),
                "wall_ms_per_pass": round((t2 - t1) / max(passes, 1) * 1000, 1),
                "ms_per_token": round((t2 - t1) / max(made, 1) * 1000, 1),
            }  # fmt: skip

        for name in a.prompts:
            ids = K.prompt_ids(tok, name)
            (plain, r0), (tree, r1) = generate(ids, False), generate(ids, True)
            run = {"prompt": name, "prompt_tokens": len(ids), "plain": r0, "tree": r1, "text": tok.decode(tree)}
            path = os.path.join(K.WORK, f"float_{name}_{a.new}.json")
            if os.path.exists(path):
                want = json.load(open(path))
                run["equal_to_float"] = [next((i for i, (x, y) in enumerate(zip(o, want)) if x != y), min(len(o), len(want))) for o in (plain, tree)]
                run["float_tokens"] = len(want)
                if tree != want:
                    run["text_float"] = tok.decode(want)
            report["runs"].append(run | {"ids_plain": plain, "ids_tree": tree})
            print(json.dumps(run, ensure_ascii=False), flush=True)
        report["health_after"] = A.health_check(s)
    json.dump(report, open(a.out, "w"), ensure_ascii=False, indent=1)
    print("health", report["health_before"], report["health_after"], "load_secs", report["load_secs"])
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
