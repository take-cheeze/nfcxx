#!/usr/bin/env python3
"""Repeat one translation N times in one process and report the best prompt and decode rates (the host may be busy:
DRAM contention from other jobs swings single runs by tens of percent)."""
import argparse, time
import numpy as np
import plamo3_chain as P
from plamo3_xdna import prompt, tokenizer_call

ap = argparse.ArgumentParser()
ap.add_argument("checkpoint")
ap.add_argument("qdir")
ap.add_argument("bdir")
ap.add_argument("--streams", type=int, default=8, help="multi-row passes in flight")
ap.add_argument("--text", default="東京の天気は明日から崩れる見込みです。気象庁によると、低気圧の影響で週末にかけて広い範囲で雨が降り、"
                "山沿いでは雪になるところもあるということです。交通機関への影響にも注意が必要です。")
ap.add_argument("--target", default="en")
ap.add_argument("--runs", type=int, default=5)
ap.add_argument("--spec", action="store_true", help="prompt lookup")
ap.add_argument("--host-attn", action="store_true", help="decode attention on the host between launches")
a = ap.parse_args()
ids = tokenizer_call(a.checkpoint, "encode", prompt(a.text, a.target))
m = P.ChainModel(a.checkpoint, a.qdir, a.bdir, streams=a.streams, npu_attn=not a.host_attn)
best_p, best_d = 1e9, 1e9
for run in range(a.runs):
    t = time.perf_counter()
    lg = P.start(m, ids)
    tp = time.perf_counter() - t
    n0 = m.t_npu
    t = time.perf_counter()
    out, passes = P.decode(m, ids, lg, 200, spec=a.spec)
    d = (time.perf_counter() - t) / max(len(out) - 1, 1)
    best_p, best_d = min(best_p, tp), min(best_d, d)
    print(f"run {run}: prompt {len(ids)} tokens {tp*1e3:.0f} ms ({tp/len(ids)*1e3:.1f} ms/token), "
          f"{len(out)} tokens in {passes} decode passes, {d*1e3:.1f} ms/token (NPU {(m.t_npu-n0)/max(len(out)-1,1)*1e3:.1f})",
          flush=True)
print(f"best: prompt {best_p*1e3:.0f} ms ({best_p/len(ids)*1e3:.1f} ms/token), decode {best_d*1e3:.1f} ms/token, "
      f"output {len(out)} tokens")
