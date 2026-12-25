#!/usr/bin/env python3
"""Kernels between a layer's GEMMs, for one fused card call a layer (o, MLP, the next layer's qkv).

nq (norm, add, norm, quantize), each core over its quarter of the rows, after a GEMM whose outputs y sit on the card:
    v = y * sy                       (y: o's output, or the cores' partial down products summed; sy its column
                                      scales)
    x = h + rms(v) * g1              (the post-norm and the residual add)
    z = x * g2                       (the next norm's gain; its 1 / rms(x) goes into the row scale)
    q = round(z * 127 / max|z|) hi and lo int8 parts, sx = max|z| / rms(x) / 127
so x_next = rms(x) * g2 = sx * (hi + lo / SPLIT_LO): the input of the next GEMM as the split GEMMs take it.
A row's scale of y is irrelevant (rms is scale-free), so y may be any GEMM's raw output (times OUT_SCALE, before
its row scale). Input (DDR): y [P, M, NB], then h [1, M, NB] fp16. Outputs, in this order: x [M, NB] fp16, q [2 M, NB]
int8 (rows hi, lo), sx [M, NB / 2] f32 (a row's scale in every lane of word 0) (`nq_source`). The constant pool: KC (with the
inv-sqrt table), then sy, g1, g2 [NB] each (`nq_consts`). The DPU computes in float18.

    python layer_kernels.py nq [--rows 64] [--mc 16] [--parts 1|4]   # build, run on one core, check
"""

import argparse
import json
import os
import re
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


def nq_chunks(Mc):
    """The chunks `nq_source` takes Mc rows in: even (two slots), of 6 .. 16 rows, 1 where there is no such split."""
    return next((n for n in range(2, Mc // 6 + 1, 2) if Mc % n == 0 and Mc // n <= 16), 1)


def nq_source(M, NB, P=1, Mc=None, chunks=1):
    """Input yh [P + 1, M, NB] fp16, row-major: y's P parts (v is their sum), then h. The kernel takes Mc rows (of
    M, the buffers' declared rows): a core's call, its arguments at an offset of c Mc rows, takes rows c Mc .. (all
    buffers 5120 bytes a row at H = 2560, inputs and outputs alike: sx padded to NB / 2 words a row). The DDR
    outputs lie in the order they are declared: [x | q | sx].
    chunks (even): the rows in that many chunks through two sets of L1 buffers, the next chunk's inputs (channel 1)
    and the last one's outputs (channel 0) on their way beside a chunk's arithmetic. A channel takes one copy at a
    time (a second waits for the first), hence the one input buffer."""
    Mc = Mc or M
    MC, CH = Mc, chunks  # the kernel's rows; below Mc is a chunk's
    assert CH == 1 or (CH % 2 == 0 and MC % CH == 0), (MC, CH)
    Mc = MC // CH
    SP = NB // 2  # sx's words a row: a row's bytes equal q's and x's
    R = P + 1  # a row's pieces: y's P, then h
    W = 3 * NB + 1  # a row's staged words: x, hi, lo, sx
    L = []
    w = L.append
    w("@A.ir_module\nclass NQ:\n    @A.prim_func")
    w(f'    def main(yh: A.Buffer(({R}, {M}, {NB}), "float16x64", scope=A.DDR)):')
    i = "        "
    w(f'{i}x = A.alloc_buffer(({M}, {NB}), "float16x64", scope=A.DDR)')
    w(f'{i}q = A.alloc_buffer(({2 * M}, {NB}), "int8x64", scope=A.DDR)')
    w(f'{i}sx = A.alloc_buffer(({M}, {SP}), "float32x64", scope=A.DDR)')
    w(f'{i}sc = A.alloc_constant(SCVAL, dtype="float32x64", scope=A.DDR)')
    w(f'{i}scl = A.alloc_buffer(({NKC + 3 * NB},), "float32x64", scope=A.L1)')
    w(f"{i}axol.atomic.copy(sc, output=scl)")
    slots = ("a", "b") if CH > 1 else ("a",)
    for t in slots:  # yh in one buffer: IFD 0 reads one, in one loop nest
        w(f'{i}yh_{t} = A.alloc_buffer(({R}, {Mc}, {NB}), "float16x64", scope=A.L1)')
        w(f'{i}x_{t} = A.alloc_buffer(({Mc}, {NB}), "float16x64", scope=A.L1)')
        w(f'{i}q_{t} = A.alloc_buffer(({2 * Mc}, {NB}), "int8x64", scope=A.L1)')
        w(f'{i}sx_{t} = A.alloc_buffer(({Mc}, 1), "float32x64", scope=A.L1)')
    w(f'{i}st = A.alloc_buffer(({Mc * W},), "float32x64", scope=A.L1)')

    def fetch(c, t):
        w(f'{i}axol.atomic.copy(yh[:, {c * Mc}:{(c + 1) * Mc}, :], output=yh_{t}, id="in{c}", channel=1)')

    def store(n, c, t):
        k = 2 * Mc if n == "q" else Mc
        w(f'{i}axol.atomic.copy({n}_{t}, output={n}[{c * k}:{(c + 1) * k}, {"0:1" if n == "sx" else ":"}], '
          f'id="{n}{c}", channel=0)')

    def wait(n, c):
        w(f'{i}A.waits("{n}{c}")')

    fetch(0, "a")
    wait("in", 0)
    for c in range(CH):  # unrolled: a loop would have to wait for a slot's outputs before its end
        t, o = slots[c % 2], slots[(c + 1) % len(slots)]
        if c + 1 < CH:
            fetch(c + 1, o)
        if c:
            store("x", c - 1, o)
        _nq_row(w, i, Mc, NB, P, W, t)
        if c:
            wait("x", c - 1)
            store("q", c - 1, o)
        _nq_casts(w, i, Mc, NB, W, t)
        if c:
            wait("q", c - 1)
            store("sx", c - 1, o)
            wait("sx", c - 1)
        if c + 1 < CH:
            wait("in", c + 1)
    for n in ("x", "q", "sx"):
        store(n, CH - 1, t)
        wait(n, CH - 1)
    for n in ("x", "q", "sx"):
        w(f"{i}A.output({n})")
    return "\n".join(L) + "\n"


def _nq_row(w, i, Mc, NB, P, W, slot):
    """The row computation of Mc rows of yh_{slot}: x, hi, lo (as float) and sx staged in st."""
    R = P + 1
    w(f"{i}with A.Datapath():")
    e = i + "    "
    w(f'{e}vs = A.decl_stream("float16x64")')
    w(f'{e}cs = A.decl_stream("float32x64")')
    w(f'{e}os = A.decl_stream("float32x64")')
    w(f"{e}for m, r, j in A.grid({Mc}, {R}, {NB}):")
    w(f"{e}    with A.IFD(num=0):")
    w(f"{e}        vs.push(yh_{slot}[r, m, j])")
    w(f"{e}for k in A.serial({NKC}):")
    w(f"{e}    with A.IFD(num=1):")
    w(f"{e}        cs.push(scl[k])")
    w(f"{e}for m, k in A.grid({Mc}, {3 * NB}):")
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
    w(f"{f}for m in A.serial({Mc}):")
    g = f + "    "
    # v = y * sy (y's parts in order, summed in the registers), sum of squares
    if P > 1:
        for k in range(NB):
            w(f'{g}xb[{k}] = A.cast(vs.pop(), "float18x64")')
        for _ in range(P - 1):
            for k in range(NB):
                w(f'{g}a = A.cast(vs.pop(), "float18x64")')
                w(f"{g}xb[{k}] = xb[{k}] + a")
    for k in range(NB):
        w(f'{g}b = A.cast(cs.pop(), "float18x64")')
        if P > 1:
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
    w(f"{e}for n in A.serial({Mc * W}):")
    w(f"{e}    with A.ODR():")
    w(f"{e}        st[n] = os.pop()")


def _nq_casts(w, i, Mc, NB, W, slot):
    """Out of the staging buffer into slot's: hi / lo -> int8 (rows 2 m, 2 m + 1), x -> fp16, sx -> f32."""
    e, f = i + "    ", i + "        "
    for src, grid, dt, dst in ((f"m * {W} + {NB} + t * {NB} + k", (Mc, 2, NB), "int8x64", f"q_{slot}[2 * m + t, k]"),
                               (f"m * {W} + k", (Mc, 1, NB), "float16x64", f"x_{slot}[m, k]"),
                               (f"m * {W} + {3 * NB}", (Mc, 1, 1), "float32x64", f"sx_{slot}[m, 0]")):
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


def nq_consts(H, sy, g1, g2):
    """The nq constant pool's values: KC, then sy, g1, g2 [H] each, as [NKC + 3 H / 64, 64] f32."""
    return np.concatenate([kc(H)] + [np.asarray(v, np.float32).reshape(-1, 64) for v in (sy, g1, g2)]).astype(np.float32)


def compile_nq(M, H, out_dir, P=1, Mc=None, consts=None, chunks=1):
    """Compiled with SC_MARK scales and gains (or consts = (sy, g1, g2)); returns the .axm (its constant pool starts
    with KC, `nq_consts` replaces it)."""
    import post_kernels

    NB = H // 64
    mark = np.full(H, SC_MARK, np.float32)
    consts = consts or (mark, mark, mark)
    axm = post_kernels._compile(nq_source(M, NB, P, Mc, chunks), out_dir, {"SCVAL": nq_consts(H, *consts)}, cls="NQ")
    z = zipfile.ZipFile(axm)
    m = json.loads(z.read("model.json"))
    const = z.read(next(p["blob_file"] for p in m["memory_pools"] if p["name"] == "ddr_constant"))
    assert const.startswith(nq_consts(H, *consts).tobytes()), "nq constants not first in the pool"
    off = {o["name"].rsplit("_", 1)[0]: o["offset"] for o in m["outputs"]}
    row = 2 * H  # every buffer's bytes a row
    want = {"x": 0, "q": M * row, "sx": 2 * M * row}
    assert off == want, f"nq outputs at {off}, not {want}"
    return axm


def nq_reference(y, h, sy, g1, g2):
    """numpy float64 of y [P, M, H], h [M, H]: (q hi, lo, sx, x) as the kernel makes them."""
    v = y.astype(np.float64).sum(0) * sy
    x = h.astype(np.float64) + v / np.sqrt((v * v).mean(-1, keepdims=True) + EPS_Y) * g1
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
    ap.add_argument("--mc", type=int, default=16, help="rows the kernel takes (a core's share)")
    ap.add_argument("--H", type=int, default=2560)
    ap.add_argument("--parts", type=int, default=1, help="y's parts, summed (4: the cores' down partials)")
    ap.add_argument("--chunks", type=int, help="the rows in that many chunks, copies beside the arithmetic "
                    "(default: `nq_chunks`; 1: all at once)")
    ap.add_argument("--compile-only", action="store_true")
    ap.add_argument("--axm", help="run this program (made with the same options and --compile-only)")
    a = ap.parse_args()
    M, H, P, Mc = a.rows, a.H, a.parts, a.mc
    NB = H // 64
    work = Path(tempfile.mkdtemp(prefix="nq-", dir=os.path.expanduser("~/plamo-metis")
                                 if not a.compile_only else None))
    rng = np.random.default_rng(0)
    sy = np.full(H, 1 / 30, np.float32)
    g1 = rng.uniform(0.5, 1.5, H).astype(np.float32)
    g2 = rng.uniform(0.5, 2.0, H).astype(np.float32)
    t = time.time()
    axm = a.axm or compile_nq(M, H, work, P, Mc, consts=(sy, g1, g2), chunks=a.chunks or nq_chunks(Mc))
    print(f"compile {time.time() - t:.0f}s: {axm}", flush=True)
    if a.compile_only:
        return
    y = rng.normal(0, 30, (P, M, NB, 64)).astype(np.float16)
    h = rng.normal(0, 2, (1, M, NB, 64)).astype(np.float16)
    h[0, :, 3, 5] = 40  # an outlier channel like the model's residual stream
    q = np.zeros((2 * M, NB, 64), np.int8)
    sx = np.zeros((M, NB // 2, 64), np.float32)
    x = np.zeros((M, NB, 64), np.float16)
    from axelera.runtime import Context

    ctx = Context()
    inst = ctx.device_connect(None, num_sub_devices=1).load_model_instance(ctx.load_model(str(axm)),
                                                                           num_sub_devices=1, aipu_cores=1)
    # rows past the kernel's: other cores' (`fused_build.py`), so this kernel must not write them. A first run
    # with other inputs, then this one: those rows must come back as the first left them.
    q1, sx1, x1 = q.copy(), sx.copy(), x.copy()
    inst.run([np.concatenate([y * 0.5, h * 2]).astype(np.float16)], [x1, q1, sx1])
    inst.run([np.concatenate([y, h])], [x, q, sx])
    print("rows past the kernel's changed by a run with other inputs (must be False): x",
          bool((x1[Mc:] != x[Mc:]).any()), "q", bool((q1[2 * Mc:] != q[2 * Mc:]).any()), "sx",
          bool((sx1[Mc:] != sx[Mc:]).any()), "sx padding", bool((sx1[:, 1:] != sx[:, 1:]).any()),
          "(rows taken changed:", bool((x1[:Mc] != x[:Mc]).any()), ")")
    dev = ctx.list_devices()[0]
    ctx.device_set_log_level(dev, "aicore0", "wrn")
    ctx.device_clear_log(dev, "aicore0")
    for _ in range(5):
        inst.run([np.concatenate([y, h])], [x1, q1, sx1])
    cyc = sorted(int(v) for v in re.findall(r"kernel_0 (\d+) cycles", ctx.device_peek_log(dev, "aicore0")))
    print(f"kernel {cyc[len(cyc) // 2] / 800:.0f} us")
    hi, lo, rsx, rx = nq_reference(y.reshape(P, M, H), h.reshape(M, H), sy, g1, g2)
    r = slice(0, Mc)  # the rows the kernel took
    xd = x.reshape(M, -1)[r].astype(np.float64)
    print("x: max rel err", np.abs(xd - rx[r]).max() / np.abs(rx[r]).max())
    print("sx: max rel err", np.abs(sx[r, 0, 0] / rsx[r] - 1).max(), "lanes equal", (sx[r, 0] == sx[r, 0, :1]).all())
    qq = q.reshape(M, 2, H)[r].astype(np.float64)
    v = (qq[:, 0] + qq[:, 1] / SPLIT_LO) * sx[r, 0, :1]
    ref = rx[r] * g2 / np.sqrt((rx[r] * rx[r]).mean(-1, keepdims=True) + EPS)
    print("rms(x) * g2 from q: max rel err", np.abs(v - ref).max() / np.abs(ref).max(),
          "hi mismatches", (qq[:, 0] != hi[r]).mean())


if __name__ == "__main__":
    sys.exit(main())
