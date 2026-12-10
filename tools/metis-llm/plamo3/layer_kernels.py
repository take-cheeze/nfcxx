#!/usr/bin/env python3
"""Kernels between a layer's GEMMs, for one fused card call a layer (o, MLP, the next layer's qkv).

nq (norm, add, norm, quantize), on every core over all rows, after a GEMM whose per-core outputs y sit on the card:
    v = y * sy                       (y: the cores' column quarters side by side ("cat", after o) or the cores'
                                      partial products summed ("sum", after down); sy its column scales)
    x = h + rms(v) * g1              (the post-norm and the residual add)
    z = x * g2                       (the next norm's gain; its 1 / rms(x) goes into the row scale)
    q = round(z * 127 / max|z|) hi and lo int8 parts, sx = max|z| / rms(x) / 127
so x_next = rms(x) * g2 = sx * (hi + lo / SPLIT_LO): the input of the next GEMM as the split GEMMs take it.
A row's scale of y is irrelevant (rms is scale-free), so y may be any GEMM's raw output (times OUT_SCALE, before
its row scale). Inputs (DDR, in this order): h [NB / NBp, M, NBp] fp16 (part-major), y. Outputs: q [2 M, NB] int8
(rows hi, lo), sx [M] f32 (a row's scale in every lane), x fp16 (`nq_source`). The constant pool: KC (with the
inv-sqrt table), then sy, g1, g2 [NB] each (`nq_consts`). The DPU computes in float18.

    python layer_kernels.py nq [--rows 64] [--mode cat|sum]   # build, run on one core, check against numpy
"""

import argparse
import json
import os
import sys
import tempfile
import time
import zipfile
from pathlib import Path

import numpy as np

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from metis_gemm import SPLIT_LO  # noqa: E402

ROUND = 1536.0  # v + ROUND - ROUND: v rounded to an integer in float18 (10-bit mantissa)
EPS = 1e-6
EPS_Y = EPS  # y's rms (sy scales it to ~1) takes the same eps (keeps zero rows finite)
# 1 / sqrt on the DPU (Omega has no RSQRT / RECIP unit op): the SDK's chained piecewise-linear table over
# [RS_LO, RS_HI] (~35% off at worst), then RS_NEWTON Newton steps y (1.5 - 0.5 m y^2) (to float18 precision)
RS_LO, RS_HI, RS_LUTS, RS_NEWTON = 1e-8, 1e8, 3, 4
# KC: 1 / H, EPS_Y, EPS, ROUND, SPLIT_LO, 127, 1 / 127, -1, -0.5, 1.5; then the table's rows
NKC = 10 + RS_LUTS
SC_MARK = 1234.5678


def rsqrt_table():
    sys.path.insert(0, os.path.expanduser("~/voyager-sdk/model_axscript"))
    from llm.luts import generate_lut_table

    return generate_lut_table("inv_sqrt", RS_LO, RS_HI, RS_LUTS).astype(np.float32)


def kc(H):
    k = np.array([1.0 / H, EPS_Y, EPS, ROUND, SPLIT_LO, 127.0, 1.0 / 127.0, -1.0, -0.5, 1.5], np.float32)
    return np.concatenate([np.repeat(k[:, None], 64, 1), rsqrt_table()])


def _rsqrt(w, g, dst, src):
    """dst = 1 / sqrt(src) (vars; t is clobbered); the table rows in kr[10:], -0.5 and 1.5 in kr[8], kr[9]."""
    w(f"{g}{dst} = A.dpu.ops.lut({src}, kr[10])")
    for k in range(1, RS_LUTS):
        w(f"{g}t = A.dpu.ops.lut({src}, kr[{10 + k}])")
        w(f"{g}{dst} = {dst} + t")
    for _ in range(RS_NEWTON):
        w(f"{g}t = {dst} * {dst}")
        w(f"{g}t = t * {src}")
        w(f"{g}t = t * kr[8]")
        w(f"{g}t = t + kr[9]")
        w(f"{g}{dst} = {dst} * t")


def nq_source(M, NB, mode="cat", P=4, x_parts=1, x_first=False):
    """y [P, M, NBp] fp16 (cat: NBp = NB / P, block p NBp + j of a row is y[p, m, j]; sum: NBp = NB, summed over p),
    h [NB / NBp, M, NBp] fp16 (part-major: the copy into L1 needs the parts' shapes equal). x out as
    [x_parts, M, NB / x_parts] (x_parts = 4: the next layer's cat-mode h). The DDR outputs lie in the order they
    are declared: [q | sx | x], or with x_first [x | q | sx]."""
    XQ = NB // x_parts
    nq, nsx, nx = "q", "sx", "x"
    NBp = NB // P if mode == "cat" else NB
    R = P + NB // NBp  # a row's pieces of NBp blocks: y's P, then h's
    W = 3 * NB + 1  # a row's staged words: x, hi, lo, sx
    L = []
    w = L.append
    w("@A.ir_module\nclass NQ:\n    @A.prim_func")
    w(f'    def main(y: A.Buffer(({P}, {M}, {NBp}), "float16x64", scope=A.DDR), '
      f'h: A.Buffer(({R - P}, {M}, {NBp}), "float16x64", scope=A.DDR)):')
    i = "        "
    decl = [f'{i}{nq} = A.alloc_buffer(({2 * M}, {NB}), "int8x64", scope=A.DDR)',
            f'{i}{nsx} = A.alloc_buffer(({M},), "float32x64", scope=A.DDR)',
            f'{i}{nx} = A.alloc_buffer(({x_parts}, {M}, {XQ}), "float16x64", scope=A.DDR)']
    for d in (decl[2:] + decl[:2] if x_first else decl):
        w(d)
    w(f'{i}sc = A.alloc_constant(SCVAL, dtype="float32x64", scope=A.DDR)')
    w(f'{i}scl = A.alloc_buffer(({NKC + 3 * NB},), "float32x64", scope=A.L1)')
    w(f"{i}axol.atomic.copy(sc, output=scl)")
    # a row's y parts, then its h, contiguous in one buffer (IFD 0 reads one buffer, in one loop nest)
    w(f'{i}yh = A.alloc_buffer(({R}, {M}, {NBp}), "float16x64", scope=A.L1)')
    w(f"{i}axol.atomic.copy(y, output=yh[0:{P}, :, :])")
    w(f"{i}axol.atomic.copy(h, output=yh[{P}:{R}, :, :])")
    w(f'{i}st = A.alloc_buffer(({M * W},), "float32x64", scope=A.L1)')
    w(f'{i}q_l1 = A.alloc_buffer(({2 * M}, {NB}), "int8x64", scope=A.L1)')
    w(f'{i}sx_l1 = A.alloc_buffer(({M},), "float32x64", scope=A.L1)')
    w(f'{i}x_l1 = A.alloc_buffer(({x_parts}, {M}, {XQ}), "float16x64", scope=A.L1)')
    # the row computation: x, hi, lo (as float) and sx staged in st
    w(f"{i}with A.Datapath():")
    e = i + "    "
    w(f'{e}vs = A.decl_stream("float16x64")')
    w(f'{e}cs = A.decl_stream("float32x64")')
    w(f'{e}os = A.decl_stream("float32x64")')
    w(f"{e}for m, r, j in A.grid({M}, {R}, {NBp}):")
    w(f"{e}    with A.IFD(num=0):")
    w(f"{e}        vs.push(yh[r, m, j])")
    w(f"{e}for k in A.serial({NKC}):")
    w(f"{e}    with A.IFD(num=1):")
    w(f"{e}        cs.push(scl[k])")
    w(f"{e}for m, k in A.grid({M}, {3 * NB}):")
    w(f"{e}    with A.IFD(num=1):")
    w(f"{e}        cs.push(scl[{NKC} + k])")
    w(f"{e}with A.DPU():")
    f = e + "    "
    w(f'{f}xb = A.array("float18x64", size={NB})')
    w(f'{f}kr = A.array("float18x64", size={NKC})')
    for r in ("a", "b", "s", "t", "u"):
        w(f'{f}{r} = A.var("float18x64")')
    w(f"{f}with A.init():")
    for k in range(NKC):
        w(f'{f}    kr[{k}] = A.cast(cs.pop(), "float18x64")')
    w(f"{f}for m in A.serial({M}):")
    g = f + "    "
    # v = y * sy, sum of squares
    if mode == "sum":  # the partials in order (p-major): summed in the registers
        for k in range(NB):
            w(f'{g}xb[{k}] = A.cast(vs.pop(), "float18x64")')
        for _ in range(P - 1):
            for k in range(NB):
                w(f'{g}a = A.cast(vs.pop(), "float18x64")')
                w(f"{g}xb[{k}] = xb[{k}] + a")
    for k in range(NB):
        w(f'{g}b = A.cast(cs.pop(), "float18x64")')
        if mode == "sum":
            w(f"{g}xb[{k}] = xb[{k}] * b")
        else:
            w(f'{g}a = A.cast(vs.pop(), "float18x64")')
            w(f"{g}xb[{k}] = a * b")
        if k == 0:
            w(f"{g}s = xb[0] * xb[0]")
        else:
            w(f"{g}t = xb[{k}] * xb[{k}]")
            w(f"{g}s = s + t")
    w(f"{g}s = A.dpu.ops.add_reduce(s)")
    w(f"{g}s = s * kr[0]")
    w(f"{g}s = s + kr[1]")
    _rsqrt(w, g, "u", "s")
    # x = h + v * inv * g1, sum of squares
    for k in range(NB):
        w(f'{g}a = A.cast(vs.pop(), "float18x64")')
        w(f'{g}b = A.cast(cs.pop(), "float18x64")')
        w(f"{g}t = xb[{k}] * u")
        w(f"{g}t = t * b")
        w(f"{g}xb[{k}] = a + t")
        if k == 0:
            w(f"{g}s = xb[0] * xb[0]")
        else:
            w(f"{g}t = xb[{k}] * xb[{k}]")
            w(f"{g}s = s + t")
    w(f"{g}s = A.dpu.ops.add_reduce(s)")
    w(f"{g}s = s * kr[0]")
    w(f"{g}s = s + kr[1]")  # one eps for both norms: (kr[0], kr[2]) here failed a DPU lowering assertion
    _rsqrt(w, g, "u", "s")  # 1 / rms(x)
    # x out, z = x * g2 in place, max |z|
    for k in range(NB):
        w(f'{g}os.push(A.cast(xb[{k}], "float32x64"))')
        w(f'{g}b = A.cast(cs.pop(), "float18x64")')
        w(f"{g}xb[{k}] = xb[{k}] * b")
        w(f"{g}t = xb[{k}] * kr[7]")
        w(f"{g}s = A.max(xb[{k}], t)" if k == 0 else f"{g}t = A.max(xb[{k}], t)")
        if k:
            w(f"{g}s = A.max(s, t)")
    w(f"{g}s = A.dpu.ops.max_reduce(s)")
    w(f"{g}t = s * kr[6]")
    w(f"{g}u = t * u")  # sx = max|z| / 127 / rms(x)
    _rsqrt(w, g, "a", "s")
    w(f"{g}a = a * a")
    w(f"{g}a = a * kr[5]")  # 127 / max|z|
    # hi: round(z * 127 / max), the remainder kept
    for k in range(NB):
        w(f"{g}t = xb[{k}] * a")
        w(f"{g}b = t + kr[3]")
        w(f"{g}b = b - kr[3]")
        w(f'{g}os.push(A.cast(b, "float32x64"))')
        w(f"{g}xb[{k}] = t - b")
    for k in range(NB):
        w(f"{g}t = xb[{k}] * kr[4]")
        w(f"{g}b = t + kr[3]")
        w(f"{g}b = b - kr[3]")
        w(f'{g}os.push(A.cast(b, "float32x64"))')
    w(f'{g}os.push(A.cast(u, "float32x64"))')
    w(f"{e}for n in A.serial({M * W}):")
    w(f"{e}    with A.ODR():")
    w(f"{e}        st[n] = os.pop()")
    # casts out of the staging buffer: hi/lo -> int8 (rows 2m, 2m + 1), x -> fp16, sx -> f32
    for src, grid, dt, dst in ((f"m * {W} + {NB} + t * {NB} + k", (M, 2, NB), "int8x64", "q_l1[2 * m + t, k]"),
                               (f"m * {W} + t * {XQ} + k", (M, x_parts, XQ), "float16x64", "x_l1[t, m, k]"),
                               (f"m * {W} + {3 * NB}", (M, 1, 1), "float32x64", "sx_l1[m]")):
        w(f"{i}with A.Datapath():")
        w(f'{e}vs = A.decl_stream("float32x64")')
        w(f'{e}os = A.decl_stream("{dt}")')
        w(f"{e}for m, t, k in A.grid{grid}:")
        w(f"{e}    with A.IFD(num=0):")
        w(f"{e}        vs.push(st[{src}])")
        w(f"{e}with A.DPU():")
        w(f'{f}a = A.var("float18x64")')
        w(f"{f}for n in A.serial({int(np.prod(grid))}):")
        w(f'{f}    a = A.cast(vs.pop(), "float18x64")')
        w(f'{f}    os.push(A.cast(a, "{dt}"))')
        w(f"{e}for m, t, k in A.grid{grid}:")
        w(f"{e}    with A.ODR():")
        w(f"{e}        {dst} = os.pop()")
    w(f"{i}axol.atomic.copy(q_l1, output={nq})")
    w(f"{i}axol.atomic.copy(sx_l1, output={nsx})")
    w(f"{i}axol.atomic.copy(x_l1, output={nx})")
    for n in ((nx, nq, nsx) if x_first else (nq, nsx, nx)):
        w(f"{i}A.output({n})")
    return "\n".join(L) + "\n"


def nq_consts(H, sy, g1, g2):
    """The nq constant pool's values: KC, then sy, g1, g2 [H] each, as [NKC + 3 H / 64, 64] f32."""
    return np.concatenate([kc(H)] + [np.asarray(v, np.float32).reshape(-1, 64) for v in (sy, g1, g2)]).astype(np.float32)


def compile_nq(M, H, out_dir, mode="cat", P=4, consts=None, x_parts=1, x_first=False):
    """Compiled with SC_MARK scales and gains (or consts = (sy, g1, g2)); returns the .axm (its constant pool starts
    with KC, `nq_consts` replaces it)."""
    import post_kernels

    NB = H // 64
    mark = np.full(H, SC_MARK, np.float32)
    consts = consts or (mark, mark, mark)
    axm = post_kernels._compile(nq_source(M, NB, mode, P, x_parts, x_first), out_dir, {"SCVAL": nq_consts(H, *consts)}, cls="NQ")
    z = zipfile.ZipFile(axm)
    m = json.loads(z.read("model.json"))
    const = z.read(next(p["blob_file"] for p in m["memory_pools"] if p["name"] == "ddr_constant"))
    assert const.startswith(nq_consts(H, *consts).tobytes()), "nq constants not first in the pool"
    off = {o["name"].rsplit("_", 1)[0]: o["offset"] for o in m["outputs"]}
    q, sx, x = 2 * M * H, M * 256, M * H * 2
    want = {"x": 0, "q": x, "sx": x + q} if x_first else {"q": 0, "sx": q, "x": q + sx}
    assert off == want, f"nq outputs at {off}, not {want}"
    ins = {o["name"].rsplit("_", 1)[0]: o["offset"] for o in m["inputs"]}
    assert ins == {"h": 0, "y": x}, f"nq inputs at {ins}"
    return axm


def nq_reference(y, h, sy, g1, g2, mode, P):
    """numpy float64: (q hi, lo, sx, x) as the kernel makes them."""
    M, NB = h.shape[0], h.shape[1]
    y = y.astype(np.float64)
    v = (y.reshape(P, M, -1, 64).transpose(1, 0, 2, 3).reshape(M, -1) if mode == "cat"
         else y.reshape(P, M, -1).sum(0)) * sy
    x = h.reshape(M, -1).astype(np.float64) + v / np.sqrt((v * v).mean(-1, keepdims=True) + EPS_Y) * g1
    z = x * g2
    mx = np.abs(z).max(-1, keepdims=True)
    t = z * 127 / mx
    hi = np.round(t)
    lo = np.round((t - hi) * SPLIT_LO)
    sx = mx[:, 0] / 127 / np.sqrt((x * x).mean(-1) + EPS)
    return hi, lo, sx, x


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("kind", choices=["nq"])
    ap.add_argument("--rows", type=int, default=64)
    ap.add_argument("--H", type=int, default=2560)
    ap.add_argument("--cores", type=int, default=4)
    ap.add_argument("--mode", default="cat", choices=["cat", "sum"])
    ap.add_argument("--compile-only", action="store_true")
    a = ap.parse_args()
    M, H, P = a.rows, a.H, a.cores
    NB = H // 64
    work = Path(tempfile.mkdtemp(prefix="nq-", dir=os.path.expanduser("~/plamo-metis")
                                 if not a.compile_only else None))
    rng = np.random.default_rng(0)
    sy = np.full(H, 1 / 30, np.float32)
    g1 = rng.uniform(0.5, 1.5, H).astype(np.float32)
    g2 = rng.uniform(0.5, 2.0, H).astype(np.float32)
    t = time.time()
    axm = compile_nq(M, H, work, a.mode, P, (sy, g1, g2))
    print(f"compile {time.time() - t:.0f}s: {axm}", flush=True)
    if a.compile_only:
        return
    NBp = NB // P if a.mode == "cat" else NB
    y = rng.normal(0, 30, (P, M, NBp, 64)).astype(np.float16)
    hr = rng.normal(0, 2, (M, NB, 64)).astype(np.float16)
    hr[:, 3, 5] = 40  # an outlier channel like the model's residual stream
    h = np.ascontiguousarray(hr.reshape(M, -1, NBp, 64).transpose(1, 0, 2, 3))  # part-major, as the kernel takes it
    import post_kernels

    q = np.zeros((2 * M, NB, 64), np.int8)
    sx = np.zeros((M, 64), np.float32)
    x = np.zeros((M, NB, 64), np.float16)
    post_kernels._run(axm, [y, h], [q, sx, x])
    hi, lo, rsx, rx = nq_reference(y, hr, sy, g1, g2, a.mode, P)
    xd = x.reshape(M, -1).astype(np.float64)
    print("x: max rel err", np.abs(xd - rx).max() / np.abs(rx).max())
    print("sx: max rel err", np.abs(sx[:, 0] / rsx - 1).max(), "lanes equal", (sx == sx[:, :1]).all())
    v = (q[0::2].reshape(M, -1) + q[1::2].reshape(M, -1) / SPLIT_LO) * sx[:, :1]
    ref = rx * g2 / np.sqrt((rx * rx).mean(-1, keepdims=True) + EPS)
    print("rms(x) * g2 from q: max rel err", np.abs(v - ref).max() / np.abs(ref).max(),
          "hi mismatches", (q[0::2].reshape(M, -1) != hi).mean())


if __name__ == "__main__":
    sys.exit(main())
