#!/usr/bin/env python3
"""Repeat one translation N times in one process and report the best prompt and decode rates (the host may be busy:
DRAM contention from other jobs swings single runs by tens of percent)."""
import argparse, time
import numpy as np
import plamo3_chain as P
from plamo3_xdna import STOP, prompt, tokenizer_call

ap = argparse.ArgumentParser()
ap.add_argument("checkpoint")
ap.add_argument("qdir")
ap.add_argument("bdir")
ap.add_argument("--prefill")
ap.add_argument("--text", default="東京の天気は明日から崩れる見込みです。気象庁によると、低気圧の影響で週末にかけて広い範囲で雨が降り、"
                "山沿いでは雪になるところもあるということです。交通機関への影響にも注意が必要です。")
ap.add_argument("--target", default="en")
ap.add_argument("--runs", type=int, default=5)
a = ap.parse_args()
ids = tokenizer_call(a.checkpoint, "encode", prompt(a.text, a.target))
m = P.ChainModel(a.checkpoint, a.qdir, a.bdir, pdir=a.prefill)
best_p, best_d, rows = 1e9, 1e9, []
for run in range(a.runs):
    m.pos = 0
    t = time.perf_counter()
    if m.pre is not None:
        m.prefill(ids[:-1])
    else:
        for tok in ids[:-1]:
            m.step(tok)
    lg = m.step(ids[-1])
    tp = time.perf_counter() - t
    n0, steps = m.t_npu, []
    out = []
    while len(out) < 80:
        nxt = int(np.argmax(lg))
        out.append(nxt)
        if nxt in STOP:
            break
        t = time.perf_counter()
        lg = m.step(nxt)
        steps.append(time.perf_counter() - t)
    d = float(np.mean(steps))
    best_p, best_d = min(best_p, tp), min(best_d, d)
    print(f"run {run}: prompt {len(ids)} tokens {tp*1e3:.0f} ms ({tp/len(ids)*1e3:.1f} ms/token), "
          f"{len(steps)} decode steps {d*1e3:.1f} ms/token (NPU {(m.t_npu-n0)/len(steps)*1e3:.1f})", flush=True)
print(f"best: prompt {best_p*1e3:.0f} ms ({best_p/len(ids)*1e3:.1f} ms/token), decode {best_d*1e3:.1f} ms/token, "
      f"output {len(out)} tokens")
