#!/usr/bin/env python3
"""card_build.py with our own task-stream kernels (gen_card.py) instead of metis_gemm's AxScript ones.

    python card_build_c.py PACKED_DIR OUT.axm --rows 64 [--cores 4]

Same model contract as card_build.py --rows R (split, interleaved hi/lo, K parts summed on the card): graphs l<i>_<m>
and head, one kernel per shape compiled for one core's column share, merged by axm_graph.merge_sharded."""
import argparse, json, os, sys, tempfile, time
import numpy as np
sys.path.insert(0, os.path.join(os.path.dirname(os.path.abspath(__file__)), ".."))
sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import axm_graph  # noqa: E402
import metis_gemm as G  # noqa: E402  (core_blobs: the same blocked layout gen_card expects)
import gen_card  # noqa: E402

MATS = ("qkv", "o", "gu", "down")
ap = argparse.ArgumentParser()
ap.add_argument("packed"); ap.add_argument("out")
ap.add_argument("--rows", type=int, default=64); ap.add_argument("--cores", type=int, default=4)
ap.add_argument("--layers", type=int, default=None, help="only the first L layers (quick tests)")
a = ap.parse_args()
L = a.layers or json.load(open(os.path.join(a.packed, "config.json")))["num_hidden_layers"]
shapes = {m: np.load(os.path.join(a.packed, f"l0.{m}.q.npy"), mmap_mode="r").shape for m in MATS}
shapes["head"] = np.load(os.path.join(a.packed, "head.q.npy"), mmap_mode="r").shape
work = tempfile.mkdtemp(prefix="cardc-", dir=os.path.dirname(os.path.abspath(a.out)))
rng = np.random.default_rng(0)
kernels = {}
for m, (K, N) in shapes.items():
    t = time.time()
    axm, n = gen_card.build(rng.integers(-127, 128, (K, N // a.cores), dtype=np.int8), a.rows, os.path.join(work, m))
    kernels[m] = str(axm)
    print(f"kernel {m} {K}x{N // a.cores}: {n} tasks, {time.time() - t:.1f}s", flush=True)
graphs = {f"l{i}_{m}": (m, G.core_blobs(np.load(os.path.join(a.packed, f"l{i}.{m}.q.npy")), a.cores))
          for i in range(L) for m in MATS}
graphs["head"] = ("head", G.core_blobs(np.load(os.path.join(a.packed, "head.q.npy")), a.cores))
t = time.time()
axm_graph.merge_sharded(a.out, kernels, graphs, a.cores)
json.dump({"rows": a.rows, "cores": a.cores, "split": True, "pipe": True, "interleave": True, "psum": True,
           "swiglu": False, "layers": L, "shapes": {m: list(s) for m, s in shapes.items()}, "cbypass": True},
          open(a.out + ".json", "w"))
print(f"merged {len(graphs)} graphs into {a.out} ({os.path.getsize(a.out) / 1e9:.2f} GB) in {time.time() - t:.0f}s")
