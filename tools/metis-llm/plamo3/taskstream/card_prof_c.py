"""Per-graph _run_graph timing (as card_prof2.py) plus a numpy check of graph l0_<m> / head for each shape.
    python card_prof_c.py CARD.axm PACKED_DIR [HEAD.q.npy]"""
import os, sys, time, numpy as np, torch
sys.path.insert(0, os.path.join(os.path.dirname(os.path.abspath(__file__)), ".."))
import plamo3_hybrid as H
axm = sys.argv[1]
packed = sys.argv[2]
head_q = sys.argv[3] if len(sys.argv) > 3 else os.path.join(packed, "head.q.npy")
g = H.CardGemm(axm)
import re
dev = g.ctx.list_devices()[0]
g.ctx.device_set_log_level(dev, "aicore0", "wrn")
rows = g.rows
rng = np.random.default_rng(0)
tot = 0
for m in ("qkv", "o", "gu", "down", "head"):
    K, N, P, x, o = g.buf[m]
    gname = lambda i: m if m == "head" else f"l{i}_{m}"
    n = 1 if m == "head" else 24
    g.inst._run_graph(graph=gname(0), inputs=[x], outputs=[o])
    g.ctx.device_clear_log(dev, "aicore0")
    ts = []
    for rep in range(3 if m == "head" else 1):
        t = time.perf_counter()
        for i in range(n): g.inst._run_graph(graph=gname(i), inputs=[x], outputs=[o])
        ts.append((time.perf_counter() - t) / n)
    run = min(ts)
    cyc = sorted(int(v) for v in re.findall(r"\[M\] \S+ (\d+) cycles", g.ctx.device_peek_log(dev, "aicore0")))
    kus = cyc[len(cyc) // 2] / 800 if cyc else float("nan")
    tot += run * n
    hi = rng.integers(-127, 128, (rows, K), dtype=np.int8); lo = rng.integers(-127, 128, (rows, K), dtype=np.int8)
    y = g(None if m == "head" else 0, m, torch.from_numpy(hi), torch.from_numpy(lo)).numpy().astype(np.float64)
    W = np.load(head_q if m == "head" else os.path.join(packed, f"l0.{m}.q.npy"),
                mmap_mode="r")
    xf = hi.astype(np.float32) + lo.astype(np.float32) / 254.0
    ref = np.concatenate([(xf @ W[:, c:c + 8192].astype(np.float32)) for c in range(0, N, 8192)], 1).astype(np.float64) * 2.0**-12
    del W
    err = np.abs(y - ref).max() / np.abs(ref).max()
    print(f"{m}: {K}x{N}: _run_graph {run*1e3:.2f} ms (core0 kernel {kus:.0f} us), check {gname(0)} max rel err {err:.2e}", flush=True)
print(f"a pass ({rows} rows, 24 layers + head): {tot*1e3:.0f} ms of _run_graph")
