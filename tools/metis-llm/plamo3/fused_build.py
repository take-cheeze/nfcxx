#!/usr/bin/env python3
"""Build the fused card model: one graph a layer, from the attention output to the next layer's qkv, the residual
stream kept on the card.

    python fused_build.py PACKED_DIR OUT.axm --act ACT_SCALES.json [--rows 64] [--groups 2] [--gb 42]

Graph l<i>_g<g> runs on every core c (`axm_graph.merge_chain`), each kernel over the last one's output on the card:
    o (core c's quarter of the columns)                    att (from the host) -> O (its columns)
    nq (barrier; core c's quarter of the rows)             h, O -> x = h + rms(o) g_post_attn, q1 = the MLP input
    the MLP (barrier; core c's quarter of the intermediate) q1 -> D_c (a partial down product)
    nq (barrier; core c's quarter of the rows)             x, D -> h = x + rms(d) g_post_mlp, q2 = the qkv input
    qkv of layer i + 1 (barrier; core c's quarter)         q2, sx2 -> the graph's output (times the row scales)
The last layer's graph runs the LM head and its gmax reduction (`post_kernels.py`) on q2 instead (the final norm's
gain in place of the next layer's) and also returns h. Group g (a set of sequences the host serves in turns) has its
own residual stream h_g on the card; graph start_g takes the embeddings into h_g and runs layer 0's qkv (its o
kernel has zero weights: O = 0, so nq's x = h). The host keeps attention: each layer it sends att (hi/lo int8)
and gets qkv (dot products times OUT_SCALE and the row scale, before the column scales). nq (`layer_kernels.py`) works in float18 on the DPU, so the residual stream is float18 / fp16
(simulate with `plamo3_hybrid.py sim --resid card`).

One pool io: [att | out (qkv_0..3 or gmax_0..3) (a pair per group with --host-io) | D_0..3 | S1 = x q1 sx1 |
head_0..3 | per group: O, h, q2, sx2]: an nq kernel's inputs lie side by side, one copy (`layer_kernels.nq_source`).
Every buffer nq reads or writes is row-major at 5120 bytes a row (H = 2560; the row scales padded to that), so a
core's nq call, its arguments c M / 4 rows further, takes rows c M / 4 ..: o's program declares the full width
and writes its quarter of the columns at its offset (`metis_gemm.source(n_out=)`).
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


def layout(M, H, C, K_att, N_qkv, N_head, GB, groups, host_io=False):
    """Byte offsets in the io pool (see the module doc); host_io: an att and an out buffer per group."""
    row = 2 * H  # bytes a row of h / x / O (fp16), q (2 int8 rows) and sx (padded)
    Y = {"att_size": 2 * M * K_att, "rows": M * row, "row": row, "O_c": (H // C) * 2, "D_c": M * row,
         "qkv_c": M * (N_qkv // C) * 2, "gmax_c": M * (N_head // C // 64 // GB) * 64 * 2,
         "head_c": M * (N_head // C) * 2}
    at = 0

    def put(name, size):
        nonlocal at
        Y[name] = at
        at += size
    for g in range(groups if host_io else 1):
        put(f"att{g}", Y["att_size"])
        put(f"out{g}", max(C * Y["qkv_c"], C * Y["gmax_c"]))
    for g in range(1, groups if not host_io else 0):  # one pair for all groups
        Y[f"att{g}"], Y[f"out{g}"] = Y["att0"], Y["out0"]
    put("D", C * Y["D_c"])  # nq reads [D_0..3 | x]
    put("S1", 3 * Y["rows"])  # nq's x | q1 | sx1
    put("head", C * Y["head_c"])
    for g in range(groups):
        put(f"O{g}", Y["rows"])  # nq reads [O_g | h_g]
        put(f"B{g}", 3 * Y["rows"])  # h_g | q2 | sx2: nq writes [x | q | sx] here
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
    ap.add_argument("--chunks", type=int, help="the MLP kernel's I chunks (`swiglu_kernel.source`; default: "
                    "1 up to 64 rows, 4 up to 128, else 10: L1 room)")
    ap.add_argument("--host-io", action="store_true", help="the host moves att, qkv, gmax and the last h itself "
                    "(card_dma.cpp), one group's while another computes: the graphs have no inputs or outputs, only "
                    "start_g takes h")
    ap.add_argument("--band", action="store_true", help="kernels that multiply a row by several column blocks at once "
                    "(`metis_gemm.source_band`): the weight stream, not the arithmetic, bounds them up to 256 rows")
    a = ap.parse_args()
    # column blocks an IMC load; o's 10 a core make no even number of pairs, and in fives they were slower than singly
    # (712 against 599 us at 160 rows: two big loads, nothing to overlap the first with)
    band = {"qkv": 2, "head": 2} if a.band else {}
    if a.band:
        a.chunks = a.chunks or 20
    if a.chunks is None:
        a.chunks = 1 if a.rows <= 64 else 4 if a.rows <= 128 else 10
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
                                 cores=1, split=True, pipe=True, psum=True, n_out=N if m == "o" else None,
                                 sx_pad=H // 128 if m == "qkv" else 0, band=band.get(m, 1)))
        print(f"kernel {m}: {time.time() - t:.0f}s", flush=True)
    t = time.time()
    K, N2 = shapes["gu"]
    axm, mconst, sc_off = SW.template(K, N2 // 2 // C, M, os.path.join(work, "mlp"), Nd=shapes["down"][1],
                                      sx_pad=H // 128, chunks=a.chunks, band=a.band)
    kernels["mlp"] = str(axm)
    print(f"kernel mlp: {time.time() - t:.0f}s", flush=True)
    nqch = LK.nq_chunks(M // C)
    kernels["nqc"] = str(LK.compile_nq(M, H, os.path.join(work, "nqc"), 1, M // C, chunks=nqch))
    kernels["nqs"] = str(LK.compile_nq(M, H, os.path.join(work, "nqs"), C, M // C, chunks=nqch))
    kernels["gmax"] = str(post_kernels.compile_gmax(M, shapes["head"][1] // C, a.gb, os.path.join(work, "gmax")))
    ins = {i["name"].rsplit("_", 1)[0]: i["offset"] for i in axm_graph.kernel_info(kernels["qkv"])["inputs"]}
    assert ins == {"x": 0, "sx": M * 2 * H}, f"qkv inputs at {ins}: not [q | sx] as nq writes them"
    print("kernels built", flush=True)

    Y = layout(M, H, C, shapes["o"][0], shapes["qkv"][1], shapes["head"][1], a.gb, a.groups, a.host_io)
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
        for c, b in enumerate(G.core_blobs(W, C, band.get(name.split("_")[-1], 1))):
            consts[f"{name}_c{c}"] = b

    NB = H // 64
    RS = (M // C) * Y["row"]  # a core's nq arguments: its rows' offset
    G_ = shapes["head"][1] // C // 64 // a.gb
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
            consts[f"l{i}_mlp_c{c}"] = SW.core_blob(mconst, sc_off, Wgu, sgu, c, C, Wd, act[i], a.chunks, a.band)
        consts[f"l{i}_nq1"], consts[f"l{i}_nq2"] = nq1(i), nq2(i)
        if i + 1 == L:
            gemm_pools("head", ld("head.q"))
            for c in range(C):
                consts[f"head_g{c}"] = post_kernels.gmax_blob(hs, c, C)
        else:
            gemm_pools(f"l{i + 1}_qkv", ld(f"l{i + 1}.qkv.q"))
        print(f"layer {i}: {time.time() - t:.0f}s", flush=True)
    for g in range(a.groups):
        B, ATT, OUT = Y[f"B{g}"], Y[f"att{g}"], Y[f"out{g}"]
        qkv_out = ("qkv", io, OUT, C * Y["qkv_c"], (C, M, shapes["qkv"][1] // C // 64, 64), "float16")
        gmax_out = ("gmax", io, OUT, C * Y["gmax_c"], (C, M, G_, 64), "float16")
        q1, q2 = (io, Y["S1"] + Y["rows"]), (io, B + Y["rows"])
        o = lambda c, w: ("o", {"ddr_input": (io, ATT), "ddr_output": (io, Y[f"O{g}"] + c * Y["O_c"]),  # noqa: E731
                                "ddr_constant": w})
        nqc = lambda c, k: ("nqc", {"ddr_input": (io, Y[f"O{g}"] + c * RS), "ddr_output": (io, Y["S1"] + c * RS),  # noqa: E731
                                    "ddr_constant": k})
        qkv = lambda c, src, i: ("qkv", {"ddr_input": src, "ddr_output": (io, OUT + c * Y["qkv_c"]),  # noqa: E731
                                         "ddr_constant": f"l{i}_qkv_c{c}"})
        graphs[f"start_g{g}"] = {
            "inputs": [("h", io, B, Y["rows"], (M, NB, 64), "float16")],
            "outputs": [] if a.host_io else [qkv_out],
            "calls": [[o(c, "zero_o"), nqc(c, "start_nq"), qkv(c, q1, 0)] for c in range(C)]}
        for i in range(L):
            last = i + 1 == L
            calls = []
            for c in range(C):
                chain = [o(c, f"l{i}_o_c{c}"), nqc(c, f"l{i}_nq1"),
                         ("mlp", {"ddr_input": q1, "ddr_output": (io, Y["D"] + c * Y["D_c"]),
                                  "ddr_constant": f"l{i}_mlp_c{c}"}),
                         ("nqs", {"ddr_input": (io, Y["D"] + c * RS),
                                  "ddr_output": (io, B + c * RS), "ddr_constant": f"l{i}_nq2"})]
                if last:
                    ho = (io, Y["head"] + c * Y["head_c"])
                    chain += [("head", {"ddr_input": q2, "ddr_output": ho, "ddr_constant": f"head_c{c}"}),
                              ("gmax", {"ddr_input": ho, "ddr_output": (io, OUT + c * Y["gmax_c"]),
                                        "ddr_constant": f"head_g{c}"})]
                else:
                    chain.append(qkv(c, q2, i + 1))
                calls.append(chain)
            outs = [gmax_out if last else qkv_out]
            if last:
                outs.append(("x", io, B, Y["rows"], (M, NB, 64), "float16"))
            graphs[f"l{i}_g{g}"] = {
                "inputs": [] if a.host_io else
                          [("att", io, ATT, Y["att_size"], (2 * M, shapes["o"][0] // 64, 64), "int8")],
                "outputs": [] if a.host_io else outs, "calls": calls}
    t = time.time()
    axm_graph.merge_chain(a.out, kernels, graphs, consts, barrier=("nqc", "mlp", "nqs", "qkv", "head"))
    meta = {"rows": M, "cores": C, "fused": True, "groups": a.groups, "layers": L, "o_scale": O_SCALE,
            "head_gmax": a.gb, "act": act, "chunks": a.chunks, "band": a.band, "split": True, "interleave": True, "psum": True,
            "shapes": {m: list(v) for m, v in shapes.items()}}
    if a.host_io:
        meta["host_io"] = Y
    json.dump(meta, open(a.out + ".json", "w"))
    print(f"merged {len(graphs)} graphs into {a.out} ({os.path.getsize(a.out) / 1e9:.2f} GB) in {time.time() - t:.0f}s")


if __name__ == "__main__":
    main()
