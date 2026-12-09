#!/usr/bin/env python3
"""8-token int4 GEMM for PLaMo prompt passes on XDNA2: one xclbin, one launch per matrix (down projection included).

Core c owns rows [c*G*16, (c+1)*G*16) as in gemv_design.py.  x is broadcast as a config object and then one
[8 tokens][512] bf16 object per 512-wide K slice; the weight stream is K-slice major ([kc][g][core] chunks), so a
core keeps all its groups' accumulators (G*16 rows x 8 tokens fp32, at most 20 KB) and emits them per 16-row group
at the end.
"""
import argparse, time
from pathlib import Path
import numpy as np
import aie.iron as iron
from aie.iron import Buffer, CompileTime, ExternalFunction, In, ObjectFifo, Out, Program, Runtime, Worker
from aie.iron.controlflow import range_
from aie.iron.dataflow import ObjectFifoLink
from aie.iron.device import NPU2, Tile
from aie.iron.runtime import TaskGroup

HERE = Path(__file__).parent
COLS, CORES, NCORE = 8, 4, 32
ROWS, KC, R = 16, 512, 8
CHUNK = ROWS * KC // 2
GSZ = ROWS * R
GMAX = 40
XOBJ = KC * R  # bf16 values a slice object
SHAPES = {"qkv": (4096, 2560), "o": (2560, 3072), "gu": (20480, 2560), "d": (2560, 10240)}


@iron.jit
def gemm8(x: In, w: In, y: Out, *, groups: CompileTime[int], kchunks: CompileTime[int]):
    G, NK = groups, kchunks
    x_ty = np.ndarray[(XOBJ,), np.dtype[np.uint16]]
    c_ty = np.ndarray[(CHUNK,), np.dtype[np.uint8]]
    col_ty = np.ndarray[(CHUNK * CORES,), np.dtype[np.uint8]]
    o_ty = np.ndarray[(GSZ,), np.dtype[np.float32]]
    colo_ty = np.ndarray[(GSZ * CORES,), np.dtype[np.float32]]
    acc_ty = np.ndarray[(GMAX * GSZ,), np.dtype[np.float32]]
    cfg_ty = np.ndarray[(8,), np.dtype[np.int32]]
    src = str(HERE / "kernels/gemm8.cc")
    K = lambda n, args: ExternalFunction(f"{n.lower()}_c", source_file=src, arg_types=args, compile_flags=[f"-DK_{n}"])
    k_gemm = K("GEMM8", [c_ty, x_ty, acc_ty, np.int32, np.int32])
    k_cfg = K("CFG8", [x_ty, cfg_ty])
    k_emit = K("EMIT8", [acc_ty, o_ty, np.int32])

    def core_fn(xf, wf, of, acc, cfg, k_gemm, k_cfg, k_emit):
        c = xf.acquire(1)
        k_cfg(c, cfg)
        xf.release(1)
        for kc in range_(cfg[1]):
            xo = xf.acquire(1)
            for g in range_(cfg[0]):
                wc = wf.acquire(1)
                k_gemm(wc, xo, acc, kc, g)
                wf.release(1)
            xf.release(1)
        for g in range_(cfg[0]):
            o = of.acquire(1)
            k_emit(acc, o, g)
            of.release(1)

    xfifo = ObjectFifo(x_ty, depth=2, name="x")
    workers, wsrc, osink = [], [], []
    for col in range(COLS):
        s = ObjectFifo(col_ty, depth=2, name=f"w{col}")
        cw = [ObjectFifo(c_ty, depth=2, name=f"w{col}_{i}") for i in range(CORES)]
        ObjectFifoLink(s.cons(), [f.prod() for f in cw], dst_offsets=[i * CHUNK for i in range(CORES)])
        co = [ObjectFifo(o_ty, depth=2, name=f"o{col}_{i}") for i in range(CORES)]
        sink = ObjectFifo(colo_ty, depth=2, name=f"o{col}")
        ObjectFifoLink([f.cons() for f in co], sink.prod(), src_offsets=[i * GSZ for i in range(CORES)])
        for i in range(CORES):
            n = col * CORES + i
            workers.append(Worker(core_fn, fn_args=[xfifo.cons(), cw[i].cons(), co[i].prod(),
                                                    Buffer(acc_ty, name=f"acc{n}"), Buffer(cfg_ty, name=f"cfg{n}"),
                                                    k_gemm, k_cfg, k_emit],
                                  tile=Tile(col, 2 + i), stack_size=0x600))
        wsrc.append(s)
        osink.append(sink)

    per_col = G * NK * CORES * CHUNK
    xw = (NK + 1) * XOBJ
    w_ty = np.ndarray[(COLS * per_col,), np.dtype[np.uint8]]
    xall_ty = np.ndarray[(xw,), np.dtype[np.uint16]]
    y_ty = np.ndarray[(NCORE * G * GSZ,), np.dtype[np.float32]]

    def seq(xb, wb, yb, xp, *h):
        wp, oc = h[:COLS], h[COLS:]
        grp = TaskGroup()
        xp.fill(xb, group=grp, sizes=[1, 1, 1, xw], strides=[0, 0, 0, 1], transfer_len=xw)
        for col in range(COLS):
            wp[col].fill(wb, group=grp, offset=col * per_col, sizes=[1, 1, 1, per_col], strides=[0, 0, 0, 1],
                         transfer_len=per_col)
        for col in range(COLS):
            oc[col].drain(yb, wait=True, group=grp, offset=col * CORES * G * GSZ, sizes=[1, G, CORES, GSZ],
                          strides=[0, GSZ, G * GSZ, 1], transfer_len=G * CORES * GSZ)
        grp.finish()

    rt = Runtime(seq, [xall_ty, w_ty, y_ty, xfifo.prod(), *[f.prod() for f in wsrc], *[f.cons() for f in osink]])
    return Program(iron.get_current_device(), rt, workers=workers).resolve_program()


def pack(q):
    """int4 codes [n, k] -> [col][kc][g][core][16 rows][KC/2 bytes] (K-slice major, low nibble first)."""
    n, k = q.shape
    G, NK = n // (NCORE * ROWS), k // KC
    u = (q.astype(np.int16) + 8).astype(np.uint8)
    b = (u[:, 0::2] | (u[:, 1::2] << 4)).astype(np.uint8)
    b = b.reshape(COLS, CORES, G, ROWS, NK, KC // 2)       # col, core, g, row, kc, bytes
    return np.ascontiguousarray(b.transpose(0, 4, 2, 1, 3, 5)).reshape(-1)


def x_buffer(xb, n, k):
    """bf16 bits [R, k] -> the broadcast stream: a config object, then per K slice [R tokens][KC]."""
    NK = k // KC
    out = np.zeros((NK + 1) * XOBJ, np.uint16)
    out[:4].view(np.int32)[:] = (n // (NCORE * ROWS), NK)
    out[XOBJ:] = xb.reshape(R, NK, KC).transpose(1, 0, 2).reshape(-1)
    return out


def unpack_out(y, n):
    """device output [core][g][16 rows][R tokens] -> [n rows, R tokens] (a view)."""
    return y[:n * R].reshape(n, R)


def build(bdir):
    for s, (n, k) in SHAPES.items():
        out = Path(bdir) / s
        out.mkdir(parents=True, exist_ok=True)
        gemm8.specialize(groups=n // (NCORE * ROWS), kchunks=k // KC).compile(
            xclbin_path=out / "final.xclbin", inst_path=out / "insts.bin")


class Prefill8:
    def __init__(self, bdir):
        from xdna_rt import Runner
        self.rt = Runner(Path(bdir) / "qkv" / "final.xclbin")
        for s in SHAPES:
            self.rt.add_insts(s, Path(bdir) / s / "insts.bin")
        kmax = max(k for _, k in SHAPES.values())
        nmax = max(n for n, _ in SHAPES.values())
        self.X = self.rt.buf(0, (kmax // KC + 1) * XOBJ * 2, np.uint16)
        self.Y = self.rt.buf(2, nmax * R * 4, np.float32)

    def weight(self, q):
        b = self.rt.buf(1, q.size // 2)
        b.a[:] = pack(q)
        b.to_dev()
        return b

    def __call__(self, name, W, xb):
        """xb: bf16 bits [R, k] -> raw dot products [n, R] (no fold, no scales)."""
        n, k = SHAPES[name]
        xs = x_buffer(xb, n, k)
        self.X.a[:xs.size] = xs
        self.X.bo.sync(__import__("pyxrt").xclBOSyncDirection.XCL_BO_SYNC_BO_TO_DEVICE, xs.size * 2, 0)
        self.rt.run(name, self.X, W, self.Y)
        self.Y.bo.sync(__import__("pyxrt").xclBOSyncDirection.XCL_BO_SYNC_BO_FROM_DEVICE, n * R * 4, 0)
        return unpack_out(self.Y.a, n)


def selftest(bdir, reps=20):
    p = Prefill8(bdir)
    rng = np.random.default_rng(0)
    for s, (n, k) in SHAPES.items():
        q = rng.integers(-8, 8, (n, k), dtype=np.int8)
        W = p.weight(q)
        xv = rng.standard_normal((R, k)).astype(np.float32)
        xb = (xv.view(np.uint32) >> 16).astype(np.uint16)
        xr = (xb.astype(np.uint32) << 16).view(np.float32)
        ts, tr = [], []
        for _ in range(reps):
            t = time.perf_counter()
            got = p(s, W, xb)
            ts.append(time.perf_counter() - t)
            t = time.perf_counter()
            p.rt.run(s, p.X, W, p.Y)
            tr.append(time.perf_counter() - t)
        got = got - 136.0 * xr.astype(np.float64).sum(1)
        ref = q.astype(np.float64) @ xr.astype(np.float64).T
        err = np.abs(got - ref).max() / np.abs(ref).max()
        print(f"{s}: {n}x{k}x{R} call {min(ts)*1e3:.3f} ms, launch {min(tr)*1e3:.3f} ms "
              f"({n*k/2/min(tr)/1e9:.1f} GB/s) err {err:.1e}")


if __name__ == "__main__":
    ap = argparse.ArgumentParser()
    ap.add_argument("bdir")
    ap.add_argument("--test", action="store_true")
    a = ap.parse_args()
    if a.test:
        selftest(a.bdir)
    else:
        iron.set_current_device(NPU2())
        build(a.bdir)
