#!/usr/bin/env python3
"""Build the fused card model: one graph a layer, from the attention output to the next layer's qkv, the residual
stream kept on the card.

    python fused_build.py PACKED_DIR OUT.axm --act ACT_SCALES.json [--rows 64] [--groups 2] [--gb 42]

Graph l<i>_g<g> runs on every core c (`axm_graph.merge_chain`), each kernel over the last one's output on the card:
    o (core c's quarter of the columns)                    att (from the host) -> O_c
    nq cat (barrier; all cores alike)                      h, O -> x = h + rms(o) g_post_attn, q1 = the MLP input
    the MLP (core c's quarter of the intermediate)         q1 -> D_c (a partial down product)
    nq sum (barrier; all cores alike)                      x, D -> h = x + rms(d) g_post_mlp, q2 = the qkv input
    qkv of layer i + 1 (core c's quarter)                  q2 -> the graph's output, with q2's row scales sx2
The last layer's graph runs the LM head and its gmax reduction (`post_kernels.py`) on q2 instead (the final norm's
gain in place of the next layer's) and also returns h. Group g (a set of sequences the host serves in turns) has its
own residual stream h_g on the card; graph start_g takes the embeddings into h_g and runs layer 0's qkv (its o
kernel has zero weights: O = 0, so nq cat's x = h). The host keeps attention: each layer it sends att (hi/lo int8)
and gets qkv and sx2. nq (`layer_kernels.py`) works in float18 on the DPU, so the residual stream is float18 / fp16
(simulate with `plamo3_hybrid.py sim --resid card`).

One pool io: [att | out (qkv_0..3 or gmax_0..3) | S1 = q1 sx1 x | D_0..3 | head_0..3 | per group: h, O = q2, sx2].
nq's outputs are made alike by every core, which all write them to one place (identical bytes).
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
import layer_kernels as LK  # noqa: E402
import metis_gemm as G  # noqa: E402
import post_kernels  # noqa: E402
import swiglu_kernel as SW  # noqa: E402

O_SCALE = 0.02  # a typical att row scale: nq's sy for o is s_o / OUT_SCALE times this (keeps rms(v) near o's)


def layout(M, H, C, K_att, N_qkv, N_head, GB, groups):
    """Byte offsets in the io pool (see the module doc)."""
    h, q, sx = M * H * 2, 2 * M * H, M * 64 * 4
    Y = {"att_size": 2 * M * K_att, "h": h, "q": q, "sx": sx, "O_c": M * (H // C) * 2, "D_c": M * H * 2,
         "qkv_c": M * (N_qkv // C) * 2, "gmax_c": M * (N_head // C // 64 // GB) * 64 * 2,
         "head_c": M * (N_head // C) * 2}
    at = 0

    def put(name, size):
        nonlocal at
        Y[name] = at
        at += size
    put("att", Y["att_size"])
    put("out", max(C * Y["qkv_c"], C * Y["gmax_c"]))
    put("S1", q + sx + h)  # nq cat's q1 | sx1 | x
    put("D", C * Y["D_c"])
    assert Y["D"] == Y["S1"] + q + sx + h  # nq sum reads [x | D]
    put("head", C * Y["head_c"])
    for g in range(groups):
        put(f"B{g}", h + q + sx)  # h_g | O_g (later q2) | sx2: nq sum writes [x | q | sx] here
    assert all(v % 64 == 0 for v in Y.values()), Y
    return Y


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("packed")
    ap.add_argument("out")
    ap.add_argument("--act", required=True, help="the MLP act's per-layer scales (`plamo3_hybrid.py calib`)")
    ap.add_argument("--rows", type=int, default=64)
    ap.add_argument("--cores", type=int, default=4)
    ap.add_argument("--gb", type=int, default=42, help="the head's gmax group (column blocks)")
    ap.add_argument("--groups", type=int, default=2, help="sequence groups, each its own residual stream")
    ap.add_argument("--layers", type=int, default=0, help="build only this many layers (a test)")
    a = ap.parse_args()
    M, C = a.rows, a.cores
    P = a.packed
    ld = lambda n: np.load(os.path.join(P, n + ".npy"))  # noqa: E731
    cfg = json.load(open(os.path.join(P, "config.json")))
    L = a.layers or cfg["num_hidden_layers"]
    H = cfg["hidden_size"]
    shapes = {m: np.load(os.path.join(P, f"l0.{m}.q.npy"), mmap_mode="r").shape for m in ("qkv", "o", "gu", "down")}
    shapes["head"] = np.load(os.path.join(P, "head.q.npy"), mmap_mode="r").shape
    act = json.load(open(a.act))
    work = tempfile.mkdtemp(prefix="fused-", dir=os.path.dirname(os.path.abspath(a.out)))
    rng = np.random.default_rng(0)
    kernels = {}
    for m in ("o", "qkv", "head"):
        t = time.time()
        K, N = shapes[m]
        kernels[m] = str(G.build(rng.integers(-127, 128, (K, N // C), dtype=np.int8), M, os.path.join(work, m),
                                 cores=1, split=True, pipe=True, psum=True))
        print(f"kernel {m}: {time.time() - t:.0f}s", flush=True)
    t = time.time()
    K, N2 = shapes["gu"]
    axm, mconst, sc_off = SW.template(K, N2 // 2 // C, M, os.path.join(work, "mlp"), Nd=shapes["down"][1])
    kernels["mlp"] = str(axm)
    print(f"kernel mlp: {time.time() - t:.0f}s", flush=True)
    kernels["nqc"] = str(LK.compile_nq(M, H, os.path.join(work, "nqc"), "cat", C))
    kernels["nqs"] = str(LK.compile_nq(M, H, os.path.join(work, "nqs"), "sum", C, x_parts=C, x_first=True))
    kernels["gmax"] = str(post_kernels.compile_gmax(M, shapes["head"][1] // C, a.gb, os.path.join(work, "gmax")))
    print("kernels built", flush=True)

    Y = layout(M, H, C, shapes["o"][0], shapes["qkv"][1], shapes["head"][1], a.gb, a.groups)
    io = "io_pool"
    consts = {}
    ones, zeros = np.ones(H, np.float32), np.zeros(H, np.float32)
    s = lambda n: ld(n).astype(np.float32).reshape(-1)  # noqa: E731
    from metis_gemm import OUT_SCALE

    def nq1(i):  # after o: v = o (up to the row's scale), the post-attention norm, then the MLP's norm
        return LK.nq_consts(H, s(f"l{i}.o.s") / OUT_SCALE * O_SCALE, s(f"l{i}.n_post_attn"), s(f"l{i}.n_mlp")).tobytes()

    def nq2(i):  # after down: v = d, the post-MLP norm, then the next layer's attention norm (or the final norm)
        g2 = s(f"l{i + 1}.n_attn") if i + 1 < L else s("norm")
        return LK.nq_consts(H, s(f"l{i}.down.s") * act[i] / OUT_SCALE, s(f"l{i}.n_post_mlp"), g2).tobytes()

    def gemm_pools(name, W):
        for c, b in enumerate(G.core_blobs(W, C)):
            consts[f"{name}_c{c}"] = b

    NBq = H // 64 // C
    G_ = shapes["head"][1] // C // 64 // a.gb
    qkv_out = ("qkv", io, Y["out"], C * Y["qkv_c"], (C, M, shapes["qkv"][1] // C // 64, 64), "float16")
    gmax_out = ("gmax", io, Y["out"], C * Y["gmax_c"], (C, M, G_, 64), "float16")
    sx_out = lambda off: ("sx", io, off, Y["sx"], (M, 64), "float32")  # noqa: E731
    consts["zero_o"] = bytes(len(G.core_blobs(ld("l0.o.q"), C)[0]))
    consts["start_nq"] = LK.nq_consts(H, ones, zeros, s("l0.n_attn")).tobytes()
    gemm_pools("l0_qkv", ld("l0.qkv.q"))
    hs = s("head.s")
    graphs = {}
    for i in range(L):
        t = time.time()
        gemm_pools(f"l{i}_o", ld(f"l{i}.o.q"))
        Wgu, sgu, Wd = ld(f"l{i}.gu.q"), s(f"l{i}.gu.s"), ld(f"l{i}.down.q")
        for c in range(C):
            consts[f"l{i}_mlp_c{c}"] = SW.core_blob(mconst, sc_off, Wgu, sgu, c, C, Wd, act[i])
        consts[f"l{i}_nq1"], consts[f"l{i}_nq2"] = nq1(i), nq2(i)
        if i + 1 == L:
            gemm_pools("head", ld("head.q"))
            for c in range(C):
                consts[f"head_g{c}"] = post_kernels.gmax_blob(hs, c, C)
        else:
            gemm_pools(f"l{i + 1}_qkv", ld(f"l{i + 1}.qkv.q"))
        print(f"layer {i}: {time.time() - t:.0f}s", flush=True)
    for g in range(a.groups):
        B = Y[f"B{g}"]
        O = lambda c: (io, B + Y["h"] + c * Y["O_c"])  # noqa: E731
        qkv = lambda c, i: ("qkv", {"ddr_input": (io, B + Y["h"]), "ddr_output": (io, Y["out"] + c * Y["qkv_c"]),  # noqa: E731
                                    "ddr_constant": f"l{i}_qkv_c{c}"})
        graphs[f"start_g{g}"] = {
            "inputs": [("h", io, B, Y["h"], (C, M, NBq, 64), "float16")],
            "outputs": [qkv_out, sx_out(Y["S1"] + Y["q"])],
            "calls": [[("o", {"ddr_input": (io, Y["att"]), "ddr_output": O(c), "ddr_constant": "zero_o"}),
                       ("nqc", {"ddr_input": (io, B), "ddr_output": (io, Y["S1"]), "ddr_constant": "start_nq"}),
                       ("qkv", {"ddr_input": (io, Y["S1"]), "ddr_output": (io, Y["out"] + c * Y["qkv_c"]),
                                "ddr_constant": f"l0_qkv_c{c}"})] for c in range(C)]}
        for i in range(L):
            last = i + 1 == L
            calls = []
            for c in range(C):
                chain = [("o", {"ddr_input": (io, Y["att"]), "ddr_output": O(c), "ddr_constant": f"l{i}_o_c{c}"}),
                         ("nqc", {"ddr_input": (io, B), "ddr_output": (io, Y["S1"]), "ddr_constant": f"l{i}_nq1"}),
                         ("mlp", {"ddr_input": (io, Y["S1"]), "ddr_output": (io, Y["D"] + c * Y["D_c"]),
                                  "ddr_constant": f"l{i}_mlp_c{c}"}),
                         ("nqs", {"ddr_input": (io, Y["S1"] + Y["q"] + Y["sx"]), "ddr_output": (io, B),
                                  "ddr_constant": f"l{i}_nq2"})]
                if last:
                    ho = (io, Y["head"] + c * Y["head_c"])
                    chain += [("head", {"ddr_input": (io, B + Y["h"]), "ddr_output": ho, "ddr_constant": f"head_c{c}"}),
                              ("gmax", {"ddr_input": ho, "ddr_output": (io, Y["out"] + c * Y["gmax_c"]),
                                        "ddr_constant": f"head_g{c}"})]
                else:
                    chain.append(qkv(c, i + 1))
                calls.append(chain)
            outs = [gmax_out if last else qkv_out, sx_out(B + Y["h"] + Y["q"])]
            if last:
                outs.append(("x", io, B, Y["h"], (C, M, NBq, 64), "float16"))
            graphs[f"l{i}_g{g}"] = {
                "inputs": [("att", io, Y["att"], Y["att_size"], (2 * M, shapes["o"][0] // 64, 64), "int8")],
                "outputs": outs, "calls": calls}
    t = time.time()
    axm_graph.merge_chain(a.out, kernels, graphs, consts, barrier=("nqc", "nqs"))
    meta = {"rows": M, "cores": C, "fused": True, "groups": a.groups, "layers": L, "o_scale": O_SCALE,
            "head_gmax": a.gb, "act": act, "split": True, "interleave": True, "psum": True,
            "shapes": {m: list(v) for m, v in shapes.items()}}
    json.dump(meta, open(a.out + ".json", "w"))
    print(f"merged {len(graphs)} graphs into {a.out} ({os.path.getsize(a.out) / 1e9:.2f} GB) in {time.time() - t:.0f}s")


if __name__ == "__main__":
    main()
