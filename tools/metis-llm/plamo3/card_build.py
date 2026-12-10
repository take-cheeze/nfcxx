#!/usr/bin/env python3
"""Build the card model of our PLaMo 3 path: every layer matrix as a graph of one multi-graph .axm.

    python card_build.py PACKED_DIR OUT.axm [--rows 32] [--cores 4] [--no-split] [--no-pipe] [--no-psum]

PACKED_DIR is plamo3_hybrid.py pack / pack-gptq output (l<i>.<m>.q.npy: int8 [K, N]). Four kernels (one per matrix
shape: qkv, o, gu, down), each compiled for one core's share of the columns and ROWS input rows; graph l<i>_<m>
runs its shape's kernel on every core, core c over its column share of layer i's matrix m (`axm_graph.merge_sharded`);
graph head is the LM head (head.q.npy), a fifth kernel.
"""

import argparse
import json
import os
import sys
import tempfile
import time

import numpy as np

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))

import axm_graph  # noqa: E402
import metis_gemm as G  # noqa: E402
import post_kernels  # noqa: E402
import swiglu_kernel as SW  # noqa: E402

MATS = ("qkv", "o", "gu", "down")


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("packed")
    ap.add_argument("out")
    ap.add_argument("--rows", type=int, default=32)
    ap.add_argument("--cores", type=int, default=4)
    ap.add_argument("--no-split", action="store_true",
                    help="ROWS plain input rows (default: ROWS output rows from 2 ROWS hi/lo input rows)")
    ap.add_argument("--no-pipe", action="store_true", help="no weight prefetch under the compute")
    ap.add_argument("--no-psum", action="store_true", help="K parts summed on the host (default: on the card)")
    ap.add_argument("--swiglu", action="store_true",
                    help="gate/up graphs return silu(gate) * up (`swiglu_kernel.py`), the row scales a second input")
    ap.add_argument("--mlp", metavar="ACT_SCALES.json",
                    help="gate/up graphs run the whole MLP (SwiGLU, act quantized at these per-layer scales, down) "
                         "and sum the cores' partial down products on the card (`post_kernels.py`); no down graphs")
    ap.add_argument("--head-gmax", type=int, default=0, metavar="GB",
                    help="the head graph returns each lane's largest scaled logit over groups of GB column blocks "
                         "(`post_kernels.py` gmax), not the logits")
    ap.add_argument("--no-mlp-sum", action="store_true", help="with --mlp: return the partials, summed on the host")
    a = ap.parse_args()
    L = json.load(open(os.path.join(a.packed, "config.json")))["num_hidden_layers"]
    shapes = {m: np.load(os.path.join(a.packed, f"l0.{m}.q.npy"), mmap_mode="r").shape for m in MATS}
    shapes["head"] = np.load(os.path.join(a.packed, "head.q.npy"), mmap_mode="r").shape
    work = tempfile.mkdtemp(prefix="card-", dir=os.path.dirname(os.path.abspath(a.out)))
    kernels = {}
    psum = not (a.no_psum or a.no_pipe or a.no_split)
    rng = np.random.default_rng(0)
    for m, (K, N) in shapes.items():
        # replaced by the swiglu / mlp kernel (a core's code memory holds ~5 kernels)
        if (m == "gu" and (a.swiglu or a.mlp)) or (m == "down" and a.mlp):
            continue
        t = time.time()
        placeholder = rng.integers(-127, 128, (K, N // a.cores), dtype=np.int8)
        kernels[m] = str(G.build(placeholder, a.rows, os.path.join(work, m), cores=1, split=not a.no_split,
                                 pipe=not a.no_pipe, psum=psum))
        print(f"kernel {m} {K}x{N}: {time.time() - t:.0f}s", flush=True)
    act_scale = json.load(open(a.mlp)) if a.mlp else None
    if a.swiglu or a.mlp:
        assert not a.no_split
        K, N2 = shapes["gu"]
        t = time.time()
        axm, const, sc_off = SW.template(K, N2 // 2 // a.cores, a.rows, os.path.join(work, "swiglu"),
                                         Nd=shapes["down"][1] if a.mlp else 0)
        kname = "mlp" if a.mlp else "swiglu"
        kernels[kname] = str(axm)
        print(f"kernel {kname}: {time.time() - t:.0f}s", flush=True)
    mlp_sum = bool(a.mlp) and not a.no_mlp_sum
    post = {}
    if mlp_sum:
        H = shapes["down"][1]
        kernels["sum"] = str(post_kernels.compile_sum(a.rows, H, a.cores, os.path.join(work, "sum")))
        post["sum"] = (H // 64 // a.cores * 64 * 2, True)  # core c sums column blocks [c Q, (c + 1) Q)
    if a.head_gmax:
        K, N = shapes["head"]
        Nc = N // a.cores
        kernels["gmax"] = str(post_kernels.compile_gmax(a.rows, Nc, a.head_gmax, os.path.join(work, "gmax")))
        post["gmax"] = (a.rows * Nc * 2, False)  # core c reduces its own logits (no barrier)
    graphs = {}
    for i in range(L):
        for m in MATS:
            if m == "down" and a.mlp:
                continue
            W = np.load(os.path.join(a.packed, f"l{i}.{m}.q.npy"))
            if m == "gu" and (a.swiglu or a.mlp):
                s = np.load(os.path.join(a.packed, f"l{i}.gu.s.npy")).astype(np.float32).reshape(-1)
                Wd = np.load(os.path.join(a.packed, f"l{i}.down.q.npy")) if a.mlp else None
                graphs[f"l{i}_gu"] = (kname, [SW.core_blob(const, sc_off, W, s, c, a.cores, Wd,
                                                           act_scale[i] if a.mlp else 1.0)
                                              for c in range(a.cores)]) + (("sum",) if mlp_sum else ())
            else:
                graphs[f"l{i}_{m}"] = (m, G.core_blobs(W, a.cores))
    graphs["head"] = ("head", G.core_blobs(np.load(os.path.join(a.packed, "head.q.npy")), a.cores))
    if a.head_gmax:
        hs = np.load(os.path.join(a.packed, "head.s.npy")).astype(np.float32).reshape(-1)
        graphs["head"] += ("gmax", [post_kernels.gmax_blob(hs, c, a.cores) for c in range(a.cores)])
    t = time.time()
    axm_graph.merge_sharded(a.out, kernels, graphs, a.cores, post)
    meta = {"rows": a.rows, "cores": a.cores, "split": not a.no_split, "pipe": not a.no_pipe, "interleave": True,
            "psum": psum, "swiglu": a.swiglu, "mlp": act_scale, "mlp_sum": mlp_sum, "head_gmax": a.head_gmax, "layers": L,
            "shapes": {m: list(s) for m, s in shapes.items()}}
    json.dump(meta, open(a.out + ".json", "w"))
    print(f"merged {len(graphs)} graphs into {a.out} ({os.path.getsize(a.out) / 1e9:.2f} GB) in {time.time() - t:.0f}s")


if __name__ == "__main__":
    main()
