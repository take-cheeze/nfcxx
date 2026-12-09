#!/usr/bin/env python3
"""int4 GEMM for NT tokens at once (prompt passes, prompt-lookup verify passes) on XDNA2: one xclbin, one launch per
matrix (down projection included).

  python prefill_design.py BDIR --tokens 8      # build (qkv, o, gu, d and a sixth of the LM head)
  python prefill_design.py BDIR --test

Core c owns rows [c*G*16, (c+1)*G*16) as in gemv_design.py.  x is broadcast as a config object and then one
[k/2][NT tokens][2] bf16 object per 512-wide K slice; the weight stream is K-slice major ([kc][g][core] chunks), so a
core keeps all its groups' accumulators (G x NT x 16 rows fp32, at most 20 KB) and emits them per 16-row group at the
end.  The kernel (kernels/gemm_rows.cc) streams at the DMA rate for 4 and 8 tokens.
"""
import argparse, time
from pathlib import Path
import numpy as np

HERE = Path(__file__).parent
COLS, CORES, NCORE = 8, 4, 32
ROWS, KC = 16, 512
CHUNK = ROWS * KC // 2
GMAX = 40
VOCAB, HEAD_PARTS = 107520, 6
SHAPES = {"qkv": (4096, 2560), "o": (2560, 3072), "gu": (20480, 2560), "d": (2560, 10240),
          "head": (VOCAB // HEAD_PARTS, 2560)}


def design(nt):
    import aie.iron as iron
    from aie.iron import Buffer, CompileTime, ExternalFunction, In, ObjectFifo, Out, Program, Runtime, Worker
    from aie.iron.controlflow import range_
    from aie.iron.dataflow import ObjectFifoLink
    from aie.iron.device import Tile
    from aie.iron.runtime import TaskGroup
    gsz, xobj = ROWS * nt, KC * nt

    @iron.jit
    def gemm(x: In, w: In, y: Out, *, groups: CompileTime[int], kchunks: CompileTime[int]):
        G, NK = groups, kchunks
        x_ty = np.ndarray[(xobj,), np.dtype[np.uint16]]
        c_ty = np.ndarray[(CHUNK,), np.dtype[np.uint8]]
        col_ty = np.ndarray[(CHUNK * CORES,), np.dtype[np.uint8]]
        o_ty = np.ndarray[(gsz,), np.dtype[np.float32]]
        colo_ty = np.ndarray[(gsz * CORES,), np.dtype[np.float32]]
        acc_ty = np.ndarray[(GMAX * gsz,), np.dtype[np.float32]]
        cfg_ty = np.ndarray[(8,), np.dtype[np.int32]]
        src = str(HERE / "kernels/gemm_rows.cc")
        K = lambda n, args: ExternalFunction(f"{n.lower()}_c", source_file=src, arg_types=args,
                                             compile_flags=[f"-DK_{n}", f"-DNT={nt}"])
        k_gemm = K("GEMM", [c_ty, x_ty, acc_ty, np.int32, np.int32])
        k_cfg = K("CFG", [x_ty, cfg_ty])
        k_emit = K("EMIT", [acc_ty, o_ty, np.int32])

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
            ObjectFifoLink([f.cons() for f in co], sink.prod(), src_offsets=[i * gsz for i in range(CORES)])
            for i in range(CORES):
                n = col * CORES + i
                workers.append(Worker(core_fn, fn_args=[xfifo.cons(), cw[i].cons(), co[i].prod(),
                                                        Buffer(acc_ty, name=f"acc{n}"), Buffer(cfg_ty, name=f"cfg{n}"),
                                                        k_gemm, k_cfg, k_emit],
                                      tile=Tile(col, 2 + i), stack_size=0x600))
            wsrc.append(s)
            osink.append(sink)

        per_col = G * NK * CORES * CHUNK
        xw = (NK + 1) * xobj
        w_ty = np.ndarray[(COLS * per_col,), np.dtype[np.uint8]]
        xall_ty = np.ndarray[(xw,), np.dtype[np.uint16]]
        y_ty = np.ndarray[(NCORE * G * gsz,), np.dtype[np.float32]]

        def seq(xb, wb, yb, xp, *h):
            wp, oc = h[:COLS], h[COLS:]
            grp = TaskGroup()
            xp.fill(xb, group=grp, sizes=[1, 1, 1, xw], strides=[0, 0, 0, 1], transfer_len=xw)
            for col in range(COLS):
                wp[col].fill(wb, group=grp, offset=col * per_col, sizes=[1, 1, 1, per_col], strides=[0, 0, 0, 1],
                             transfer_len=per_col)
            for col in range(COLS):
                oc[col].drain(yb, wait=True, group=grp, offset=col * CORES * G * gsz, sizes=[1, G, CORES, gsz],
                              strides=[0, gsz, G * gsz, 1], transfer_len=G * CORES * gsz)
            grp.finish()

        rt = Runtime(seq, [xall_ty, w_ty, y_ty, xfifo.prod(), *[f.prod() for f in wsrc], *[f.cons() for f in osink]])
        return Program(iron.get_current_device(), rt, workers=workers).resolve_program()

    return gemm


def pack(q):
    """int4 codes [n, k] -> [col][kc][g][core][k/2 = 256][16 rows][2 k] nibbles (K-slice major, low nibble first)."""
    n, k = q.shape
    G, NK = n // (NCORE * ROWS), k // KC
    u = (q.astype(np.int16) + 8).astype(np.uint8)
    u = u.reshape(COLS, CORES, G, ROWS, NK, KC // 2, 2)              # col core g r kc k2 k
    u = u.transpose(0, 4, 2, 1, 5, 3, 6).reshape(-1)                  # col kc g core k2 r k
    return (u[0::2] | (u[1::2] << 4)).astype(np.uint8)


def x_buffer(xb, n, k):
    """bf16 bits [NT, k] -> the broadcast stream: a config object, then per K slice [k/2][NT tokens][2]."""
    nt, NK = xb.shape[0], k // KC
    out = np.zeros((NK + 1) * KC * nt, np.uint16)
    out[:4].view(np.int32)[:] = (n // (NCORE * ROWS), NK)
    out[KC * nt:] = xb.reshape(nt, NK, KC // 2, 2).transpose(1, 2, 0, 3).reshape(-1)
    return out


def unpack_out(y, n, nt):
    """device output [core][g][token][16 rows] -> [n rows, NT tokens] (a view)."""
    return y[:n * nt].reshape(n // ROWS, nt, ROWS).transpose(0, 2, 1).reshape(n, nt)


def build(bdir, nt):
    import aie.iron as iron
    from aie.iron.device import NPU2
    iron.set_current_device(NPU2())
    gemm = design(nt)
    for s, (n, k) in SHAPES.items():
        out = Path(bdir) / s
        out.mkdir(parents=True, exist_ok=True)
        gemm.specialize(groups=n // (NCORE * ROWS), kchunks=k // KC).compile(
            xclbin_path=out / "final.xclbin", inst_path=out / "insts.bin")
    (Path(bdir) / "tokens").write_text(f"{nt}\n")


class MultiRow:
    """NT-token GEMMs: weight(q) packs a matrix into a BO, (name, W, xb [NT, k] bf16 bits) -> raw [n, NT]."""

    def __init__(self, bdir):
        import pyxrt
        from xdna_rt import Runner
        self.pyxrt = pyxrt
        self.nt = int((Path(bdir) / "tokens").read_text())
        self.rt = Runner(Path(bdir) / "qkv" / "final.xclbin")
        for s in SHAPES:
            self.rt.add_insts(s, Path(bdir) / s / "insts.bin")
        kmax = max(k for _, k in SHAPES.values())
        nmax = max(n for n, _ in SHAPES.values())
        self.X = self.rt.buf(0, (kmax // KC + 1) * KC * self.nt * 2, np.uint16)
        self.Y = self.rt.buf(2, nmax * self.nt * 4, np.float32)

    def weight(self, q):
        b = self.rt.buf(1, q.size // 2)
        b.a[:] = pack(q)
        b.to_dev()
        return b

    def stage(self, name, xb):
        """x for every launch of this shape until the next stage() (written in place: no temporaries)"""
        n, k = SHAPES[name]
        nt, NK = self.nt, k // KC
        size = (NK + 1) * KC * nt
        self.X.a[:4].view(np.int32)[:] = (n // (NCORE * ROWS), NK)
        np.copyto(self.X.a[KC * nt:size].reshape(NK, KC // 2, nt, 2),
                  xb.reshape(nt, NK, KC // 2, 2).transpose(1, 2, 0, 3))
        self.X.bo.sync(self.pyxrt.xclBOSyncDirection.XCL_BO_SYNC_BO_TO_DEVICE, size * 2, 0)

    def run(self, name, W):
        """raw dot products as [n/16 groups, NT tokens, 16 rows] (a view of the output BO)"""
        n = SHAPES[name][0]
        self.rt.run(name, self.X, W, self.Y)
        self.Y.bo.sync(self.pyxrt.xclBOSyncDirection.XCL_BO_SYNC_BO_FROM_DEVICE, n * self.nt * 4, 0)
        return self.Y.a[:n * self.nt].reshape(n // ROWS, self.nt, ROWS)

    def finish(self, raw, fold, scale, out=None):
        """(raw - fold[token]) * scale[row] as [NT, n] float32, transposing on the way"""
        g = raw.shape[0]
        out = np.empty((self.nt, g * ROWS), np.float32) if out is None else out
        o3 = out.reshape(self.nt, g, ROWS)
        np.subtract(raw.transpose(1, 0, 2), fold[:, None, None], out=o3)
        o3 *= scale.reshape(g, ROWS)
        return out

    def __call__(self, name, W, xb):
        """xb: bf16 bits [NT, k] -> raw dot products [n, NT] (no fold, no scales)."""
        self.stage(name, xb)
        return unpack_out(self.run(name, W).reshape(-1), SHAPES[name][0], self.nt)


def selftest(bdir, reps=20):
    p = MultiRow(bdir)
    rng = np.random.default_rng(0)
    for s, (n, k) in SHAPES.items():
        q = rng.integers(-8, 8, (n, k), dtype=np.int8)
        W = p.weight(q)
        xv = rng.standard_normal((p.nt, k)).astype(np.float32)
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
        print(f"{s}: {n}x{k}x{p.nt} call {min(ts)*1e3:.3f} ms, launch {min(tr)*1e3:.3f} ms "
              f"({n*k/2/min(tr)/1e9:.1f} GB/s) err {err:.1e}")


if __name__ == "__main__":
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("bdir")
    ap.add_argument("--tokens", type=int, default=8, help="a multiple of 4 (at most 8: accumulators fill core memory)")
    ap.add_argument("--test", action="store_true")
    a = ap.parse_args()
    if a.test:
        selftest(a.bdir)
    else:
        build(a.bdir, a.tokens)
