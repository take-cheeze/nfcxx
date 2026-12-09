#!/usr/bin/env python3
"""One XDNA2 xclbin for every int4 GEMV of a decoder step (y = W x, x bf16, W int4 per-row scale).

32 cores (8 columns x 4).  Core c owns rows [c*G*16, (c+1)*G*16) of the matrix.  Each column streams its
cores' weight chunks (16 rows x 512 k nibbles = 4 KB) shim -> memtile -> split to its 4 cores.  x is
broadcast with a 16-word header (G, K/512).  Cores write fp32 partial dot products; the host applies
the -136*sum(x) fold and the row scales.  The core program reads G and K from the header, so every
matrix shape shares the xclbin and only the instruction stream (runtime sequence) differs.
"""
import argparse, time
from pathlib import Path
import numpy as np
import aie.iron as iron
from aie.iron import CompileTime, ExternalFunction, In, ObjectFifo, Out, Program, Runtime, Worker
from aie.iron.controlflow import range_
from aie.iron.dataflow import ObjectFifoLink
from aie.iron.device import NPU2, Tile
from aie.iron.runtime import TaskGroup

HERE = Path(__file__).parent
COLS, CORES, NCORE = 8, 4, 32
ROWS, KC = 16, 512
CHUNK = ROWS * KC // 2
KMAX = 10240
XHDR = 16
XWORDS = XHDR + KMAX // 2
OUTMAX = 3360  # 107520 / 32 (LM head)


def wbytes(n, k):
    return n * k // 2


@iron.jit
def gemv(x: In, w: In, y: Out, *, groups: CompileTime[int], kchunks: CompileTime[int], wdepth: CompileTime[int]):
    G, KCN = groups, kchunks
    x_ty = np.ndarray[(XWORDS,), np.dtype[np.int32]]
    c_ty = np.ndarray[(CHUNK,), np.dtype[np.uint8]]
    col_ty = np.ndarray[(CHUNK * CORES,), np.dtype[np.uint8]]
    o_ty = np.ndarray[(OUTMAX,), np.dtype[np.float32]]
    colo_ty = np.ndarray[(OUTMAX * CORES,), np.dtype[np.float32]]
    kern = ExternalFunction("gemv_i4", source_file=str(HERE / "kernels/gemv_i4.cc"),
                            arg_types=[c_ty, x_ty, o_ty, np.int32, np.int32],
                            compile_flags=[f"-DROWS={ROWS}", f"-DKC={KC}"])

    def core_fn(xf, wf, of, kern):
        xo = xf.acquire(1)
        oo = of.acquire(1)
        ng = xo[0]
        nk = xo[1]
        for g in range_(ng):
            for kc in range_(nk):
                wc = wf.acquire(1)
                kern(wc, xo, oo, kc, g)
                wf.release(1)
        of.release(1)
        xf.release(1)

    xfifo = ObjectFifo(x_ty, depth=1, name="x")
    workers, wsrc, osink = [], [], []
    for col in range(COLS):
        src = ObjectFifo(col_ty, depth=wdepth, name=f"w{col}")
        cw = [ObjectFifo(c_ty, depth=wdepth, name=f"w{col}_{i}") for i in range(CORES)]
        ObjectFifoLink(src.cons(), [f.prod() for f in cw], dst_offsets=[i * CHUNK for i in range(CORES)])
        co = [ObjectFifo(o_ty, depth=1, name=f"o{col}_{i}") for i in range(CORES)]
        sink = ObjectFifo(colo_ty, depth=1, name=f"o{col}")
        ObjectFifoLink([f.cons() for f in co], sink.prod(), src_offsets=[i * OUTMAX for i in range(CORES)])
        for i in range(CORES):
            workers.append(Worker(core_fn, fn_args=[xfifo.cons(), cw[i].cons(), co[i].prod(), kern],
                                  tile=Tile(col, 2 + i), stack_size=0x600))
        wsrc.append(src)
        osink.append(sink)

    per_col = G * KCN * CORES * CHUNK
    w_ty = np.ndarray[(COLS * per_col,), np.dtype[np.uint8]]
    y_ty = np.ndarray[(NCORE * OUTMAX,), np.dtype[np.float32]]

    def seq(xb, wb, yb, xp, *h):
        wp, oc = h[:COLS], h[COLS:]
        grp = TaskGroup()
        xp.fill(xb, group=grp, sizes=[1, 1, 1, XWORDS], strides=[0, 0, 0, 1], transfer_len=XWORDS)
        for col in range(COLS):
            wp[col].fill(wb, group=grp, offset=col * per_col, sizes=[1, 1, 1, per_col], strides=[0, 0, 0, 1],
                         transfer_len=per_col)
        for col in range(COLS):
            oc[col].drain(yb, wait=True, group=grp, offset=col * CORES * OUTMAX, sizes=[1, 1, 1, CORES * OUTMAX],
                          strides=[0, 0, 0, 1], transfer_len=CORES * OUTMAX)
        grp.finish()

    rt = Runtime(seq, [x_ty, w_ty, y_ty, xfifo.prod(), *[f.prod() for f in wsrc], *[f.cons() for f in osink]])
    return Program(iron.get_current_device(), rt, workers=workers).resolve_program()


def pack(q, n, k):
    """int4 codes q [n, k] (-8..7) -> DDR layout [col][g][kc][core][16 rows][256 B]."""
    G, KCN = n // (NCORE * ROWS), k // KC
    u = (q.astype(np.int16) + 8).astype(np.uint8)
    b = (u[:, 0::2] | (u[:, 1::2] << 4)).astype(np.uint8)  # [n, k/2]
    b = b.reshape(COLS, CORES, G, ROWS, KCN, KC // 2)  # rows: core-major then group, row
    return np.ascontiguousarray(b.transpose(0, 2, 4, 1, 3, 5)).reshape(-1)


def build(out, n, k, wdepth=2):
    out = Path(out)
    out.mkdir(parents=True, exist_ok=True)
    d = gemv.specialize(groups=n // (NCORE * ROWS), kchunks=k // KC, wdepth=wdepth)
    d.compile(xclbin_path=out / "final.xclbin", inst_path=out / "insts.bin")
    return out


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("-n", type=int, default=4096)
    ap.add_argument("-k", type=int, default=2560)
    ap.add_argument("--wdepth", type=int, default=2)
    ap.add_argument("--out", required=True)
    ap.add_argument("--compile-only", action="store_true")
    ap.add_argument("--reps", type=int, default=20)
    a = ap.parse_args()
    iron.set_current_device(NPU2())
    t = time.time()
    out = build(a.out, a.n, a.k, a.wdepth)
    print(f"compiled in {time.time()-t:.1f}s")
    if a.compile_only:
        return
    from xdna_rt import Runner
    kk = Runner(out / "final.xclbin")
    kk.add_insts("g", out / "insts.bin")
    rng = np.random.default_rng(0)
    q = rng.integers(-8, 8, (a.n, a.k), dtype=np.int8)
    xv = rng.standard_normal(a.k).astype(np.float32)
    xbf = (xv.view(np.uint32) >> 16).astype(np.uint16)  # truncate to bf16
    xr = (xbf.astype(np.uint32) << 16).view(np.float32)
    X = kk.buf(0, XWORDS * 4, np.int32)
    W = kk.buf(1, wbytes(a.n, a.k))
    Y = kk.buf(2, NCORE * OUTMAX * 4, np.float32)
    X.a[:] = 0
    X.a[0], X.a[1] = a.n // (NCORE * ROWS), a.k // KC
    X.a.view(np.uint16)[2 * XHDR:2 * XHDR + a.k] = xbf
    X.to_dev()
    W.a[:] = pack(q, a.n, a.k)
    W.to_dev()
    ts = []
    for _ in range(a.reps):
        t = time.perf_counter()
        kk.run("g", X, W, Y)
        ts.append(time.perf_counter() - t)
    Y.from_dev()
    G = a.n // (NCORE * ROWS)
    y = Y.a.reshape(NCORE, OUTMAX)[:, :G * ROWS].reshape(-1) - 136.0 * xr.astype(np.float64).sum()
    ref = q.astype(np.float64) @ xr.astype(np.float64)
    err = np.abs(y - ref).max() / np.abs(ref).max()
    b = min(ts)
    print(f"n={a.n} k={a.k}: best {b*1e3:.3f} ms ({wbytes(a.n,a.k)/b/1e9:.1f} GB/s) median {np.median(ts)*1e3:.3f} ms; "
          f"max rel err {err:.2e}")


if __name__ == "__main__":
    main()
