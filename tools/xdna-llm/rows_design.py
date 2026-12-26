#!/usr/bin/env python3
"""Fused multi-row chain on XDNA2: an op list (chain_design.py's layer launch) for 16 tokens (prompt and draft-tree
passes) or 32 (bulk translation), xclbins of their own.  scripts/uopgen/targets/xdna_chain.rb plans it: the sizes that
fit a core, the op table that the cores run, the DDR transfers and the weights' order.  This file builds the plan with
IRON and packs a launch's data; docs/notes/uop-xdna-chain.md has the plan's format.

All 32 cores split every matrix by rows, core-major.  One core cannot hold 16 tokens' vectors, so each keeps its own rows
of the residual stream; an rms needs every core's sum of squares: the sums (16 floats a core for 16 tokens, one
broadcast piece) go through DDR and back.  Inputs of a GEMM are broadcast a K slice at a time.  A launch loads the
residual stream and leaves the new one in DDR, so launches of several passes can interleave."""
import json
import shutil
import subprocess
from pathlib import Path
import numpy as np
from chain_design import COLS, CORES, NCORE, PIECE, ROWS

HERE = Path(__file__).parent
PLANNER = HERE.parents[1] / "scripts/uopgen/targets/xdna_chain.rb"
FIELDS = "rep nk groups residual rgain add norm ngain maps mstep mfn output".split()
# record r's field i is word 1 + max_recs i + r of the config piece


class Plan:
    def __init__(self, path):
        self.path = str(path)
        p = self.p = json.loads(Path(path).read_text())
        self.NT, self.KC, self.GA, self.GH, self.HID = p["nt"], p["kc"], p["ga"], p["gh"], p["hid"]
        self.BITS = p["bits"]
        self.CODEB = ROWS * self.KC * self.BITS // 8
        self.CHUNKB = self.CODEB + ROWS * 4
        self.HEADB = p["head_words"] * 4  # the weight buffer starts with the config piece and the gains
        self.A_H, self.A_XO, self.A_Y, self.ARENA = p["a_stream"], p["a_input"], p["a_out"], p["arena"]
        self.KINDS = p["kinds"]

    def wbytes(self, kind):
        return self.KINDS[kind]["weight_bytes"]

    def pack_launch(self, kind, mats, gains):
        """a launch's weight buffer: mats {name: (int codes [rows, cols], row scales)}, gains {name: [width]}.  The plan's
        padding is 0: of the rows (of each half, if a map takes pairs), the columns and the gains"""
        k, p = self.KINDS[kind], self.p
        cfg = np.zeros(PIECE, np.int32)
        cfg[:p["cfg_words"]] = k["config"]
        g = np.zeros((p["max_gains"], self.HID), np.float32)
        for i, n in enumerate(k["gains"]):
            g[i, :p["width"]] = gains[n]
        head = np.concatenate([cfg.view(np.float32), g.reshape(p["max_gains"], NCORE, -1).transpose(1, 0, 2).reshape(-1)])
        out = np.zeros((self.HEADB + k["weight_bytes"]), np.uint8)
        out[:head.size * 4] = head.view(np.uint8)
        w = []
        for m in k["matrices"]:
            q, s = mats[m["name"]]
            assert q.shape[1] == m["cols"] and len(q) <= m["rows"], f"{kind} {m['name']}: {q.shape}, planned {m['rows'], m['cols']}"
            if q.shape != (m["n"], m["k"]):
                h = 2 if m["pairs"] else 1
                r = np.arange(len(q)) if h == 1 else np.concatenate([np.arange(len(q) // 2) + i * m["n"] // 2 for i in range(2)])
                q0, s0 = q, s
                q, s = np.zeros((m["n"], m["k"]), q.dtype), np.zeros(m["n"], np.float32)
                q[r, :m["cols"]], s[r] = q0, s0
            w += [self.pack(q, s, self.order(m, j)) for j in range(m["parts"])]
        out[self.HEADB:] = np.concatenate(w, 1).reshape(-1)
        return out

    def order(self, m, part):
        """the rows of a part of a matrix.  A part is a range of them, but for those that a map takes in pairs: a range of
        each core's, its groups alternate 16 rows of the first half and the same 16 of the second"""
        n = m["n"]
        if not m["pairs"]:
            return slice(part * n // m["parts"], (part + 1) * n // m["parts"])
        r = np.arange(n // 2).reshape(NCORE, m["parts"], -1, ROWS)[:, part].reshape(-1, ROWS)
        return np.stack([r, r + n // 2], 1).reshape(-1)

    def pack(self, q, s, order=None):
        """int4 or int8 codes q [n, k], row scales s -> [col][bytes]: chunks [kc][g][core] of [KC / 8 k blocks][2 halves of 8
        rows][8 rows][8 k] codes and the 16 scales"""
        if order is not None:
            q, s = q[order], s[order]
        n, k = q.shape
        G, NK, KC = n // (NCORE * ROWS), k // self.KC, self.KC
        if self.BITS == 8:
            b = q.astype(np.int8).view(np.uint8).reshape(COLS, CORES, G, 2, 8, NK, KC // 8, 8)
        else:
            u = (q.astype(np.int8) & 15).astype(np.uint8)
            b = (u[:, 0::2] | (u[:, 1::2] << 4)).reshape(COLS, CORES, G, 2, 8, NK, KC // 8, 4)
        b = b.transpose(0, 5, 2, 1, 6, 3, 4, 7).reshape(COLS, NK, G, CORES, self.CODEB)
        sc = np.ascontiguousarray(s.astype(np.float32)).view(np.uint8).reshape(COLS, CORES, G, ROWS * 4)
        sc = np.broadcast_to(sc.transpose(0, 2, 1, 3)[:, None], (COLS, NK, G, CORES, ROWS * 4))
        return np.concatenate([b, sc], -1).reshape(COLS, -1)


class Launches:
    """a build's launches in a hardware context of their own, an arena a stream; W is a launch's weight buffer (weight()).
    The host writes the residual stream (kinds that begin with a norm) or the first matmul's input into ar[s] before
    start(); result() is the output [n / 16][NT][16], and the new stream is synced too if asked"""

    def __init__(self, bdir, streams):
        import pyxrt
        from xdna_rt import Runner
        self.D = D = Plan(Path(bdir) / "plan.json")
        self.nt, self.dirs, self.done = D.NT, pyxrt.xclBOSyncDirection, pyxrt.ert_cmd_state.ERT_CMD_STATE_COMPLETED
        self.rt = Runner(Path(bdir) / next(iter(D.KINDS)) / "final.xclbin")
        for k in D.KINDS:
            self.rt.add_insts(k, Path(bdir) / k / "insts.bin")
        self.ar = [self.rt.buf(0, D.ARENA * 4, np.float32) for _ in range(streams)]
        for b in self.ar:
            b.a[:] = 0
            b.to_dev()

    def weight(self, kind, mats, gains):
        b = self.rt.buf(1, self.D.HEADB + self.D.wbytes(kind))
        b.a[:] = self.D.pack_launch(kind, mats, gains)
        b.to_dev()
        return b

    def start(self, s, name, W):
        D, b = self.D, self.ar[s]
        off, n = (D.A_XO, D.p["input"] * D.NT // 2) if D.KINDS[name]["host_input"] else (D.A_H, D.HID * D.NT)
        b.bo.sync(self.dirs.XCL_BO_SYNC_BO_TO_DEVICE, n * 4, off * 4)
        return self.rt.start(name, b, W)

    def result(self, s, name, run, stream=False):
        st = run.wait(60000)
        if st != self.done:
            raise RuntimeError(f"{name}: {st}")
        D, b = self.D, self.ar[s]
        n = D.KINDS[name]["output"]
        b.bo.sync(self.dirs.XCL_BO_SYNC_BO_FROM_DEVICE, n * 4, D.A_Y * 4)
        if stream:
            b.bo.sync(self.dirs.XCL_BO_SYNC_BO_FROM_DEVICE, D.HID * D.NT * 4, D.A_H * 4)
        return b.a[D.A_Y:D.A_Y + n]


def design(L, kind):
    """the IRON program of one kind: its instruction stream differs, the cores' program does not"""
    import aie.iron as iron
    from aie.iron import Buffer, ExternalFunction, ObjectFifo, Program, Runtime, Worker
    from aie.iron.controlflow import range_
    from aie.iron.dataflow import ObjectFifoLink
    from aie.iron.device import Tile
    from aie.iron.runtime import TaskGroup
    f32, i32, NT, GH, P = np.float32, np.int32, L.NT, L.GH, L.p
    ty = lambda n, t=f32: np.ndarray[(n,), np.dtype[t]]
    piece_ty, c_ty, o_ty = ty(PIECE), ty(L.CHUNKB, np.uint8), ty(ROWS)
    SP, SLP = NT // 16, L.KC * NT // 2 // PIECE  # pieces of the cores' sums, of a K slice
    # one buffer: accumulators, this core's residual stream, its gains (rows_chain.cc's M_H, M_GB)
    M_H = L.GA * NT * ROWS
    M_GB = M_H + GH * NT * ROWS
    NG = P["max_gains"] * GH * ROWS
    m_ty, x_ty, st_ty = ty(M_GB + NG), ty(L.KC * NT * 2 * 9 // 8 // 4), ty(NT)
    cfg_ty = ty(P["cfg_words"], i32)
    src = str(HERE / "kernels/rows_chain.cc")

    def K(name, args):
        return ExternalFunction(f"{name.lower()}_c", source_file=src, arg_types=args,
                                compile_flags=[f"-DK_{name}", f"-DNT={NT}", f"-DKC={L.KC}", f"-DGA={L.GA}", f"-DGH={GH}",
                                               f"-DWIDTH={P['width']}", f"-I{Path(L.path).resolve().parent}",
                                               f"-DBITS={L.BITS}", f"-DEPS={P['eps']!r}f",
                                               f"-DCFG={P['cfg_words']}"])

    kerns = [K("RCFG", [piece_ty, cfg_ty]), K("PICK", [piece_ty, m_ty, i32, i32, i32, i32]),
             K("LDXS", [piece_ty, x_ty, i32]), K("GEMMS", [c_ty, x_ty, m_ty, i32, i32, i32]),
             K("PSS", [m_ty, o_ty, i32, i32]), K("RMSI", [piece_ty, st_ty, i32]), K("RESR", [m_ty, st_ty, i32]),
             K("ADDR", [m_ty]),
             K("NXR", [m_ty, st_ty, i32, i32]), K("MAPR", [m_ty, i32, i32]), K("EMX", [m_ty, o_ty, i32, i32]),
             K("EMR", [m_ty, o_ty, i32])]

    def core_fn(vin, wf, of, cfg, m, x, st, k_cfg, k_pick, k_ldxs, k_gemm, k_pss, k_rms, k_res, k_add, k_nx, k_map, k_emx, k_emr,
                core):
        def pieces(n, fn):
            for i in range_(n):
                p = vin.acquire(1)
                fn(p, i)
                vin.release(1)

        def emit(n, fn, start=0):
            for i in range_(start, start + n) if start else range_(n):
                o = of.acquire(1)
                fn(o, i)
                of.release(1)

        def rms(off):
            emit(SP, lambda o, i: k_pss(m, o, off, i))
            pieces(SP, lambda p, i: k_rms(p, st, i))

        pieces(1, lambda p, i: k_cfg(p, cfg))
        pieces(P["gain_pieces"], lambda p, i: k_pick(p, m, M_GB, i, core, NG))
        pieces(P["stream_pieces"], lambda p, i: k_pick(p, m, M_H, i, core, GH * NT * ROWS))
        for r in range_(cfg[0]):  # the records; a loop over a 0 or 1 of the table is an if
            f = {n: cfg[r + (1 + P["max_recs"] * i)] for i, n in enumerate(FIELDS)}
            for _ in range_(f["rep"]):
                for kc in range_(f["nk"]):
                    pieces(SLP, lambda p, i: k_ldxs(p, x, i))
                    for g in range_(f["groups"]):
                        w = wf.acquire(1)
                        k_gemm(w, x, m, kc, f["nk"], g)
                        wf.release(1)
                for _ in range_(f["residual"]):
                    rms(0)
                    k_res(m, st, f["rgain"])
                for _ in range_(f["add"]):
                    k_add(m)
                for _ in range_(f["norm"]):
                    rms(M_H)
                    for g in range_(GH):
                        k_nx(m, st, g, f["ngain"])
                        emit(NT // 2, lambda o, j: k_emx(m, o, g, j))
                for i in range_(f["maps"]):
                    g = i * f["mstep"]
                    k_map(m, g, f["mfn"])
                    emit(NT // 2, lambda o, j: k_emx(m, o, g, j))
                emit(f["output"], lambda o, i: k_emr(m, o, i))
        emit(GH * NT, lambda o, i: k_emr(m, o, i), start=M_H // ROWS)

    vin = ObjectFifo(piece_ty, depth=3, name="vin")
    workers, wsrc, osink = [], [], []
    for col in range(COLS):
        s = ObjectFifo(ty(L.CHUNKB * CORES, np.uint8), depth=2, name=f"w{col}")
        cw = [ObjectFifo(c_ty, depth=2, name=f"w{col}_{i}") for i in range(CORES)]
        ObjectFifoLink(s.cons(), [f.prod() for f in cw], dst_offsets=[i * L.CHUNKB for i in range(CORES)])
        co = [ObjectFifo(o_ty, depth=2, name=f"o{col}_{i}") for i in range(CORES)]
        sink = ObjectFifo(ty(ROWS * CORES), depth=2, name=f"o{col}")
        ObjectFifoLink([f.cons() for f in co], sink.prod(), src_offsets=[i * ROWS for i in range(CORES)])
        for i in range(CORES):
            c = col * CORES + i
            bufs = [Buffer(t, name=f"{n}{c}") for n, t in (("cfg", cfg_ty), ("m", m_ty), ("x", x_ty), ("st", st_ty))]
            workers.append(Worker(core_fn, fn_args=[vin.cons(depth=3), cw[i].cons(), co[i].prod(), *bufs, *kerns, c],
                                  tile=Tile(col, 2 + i), stack_size=P["stack"]))
        wsrc.append(s)
        osink.append(sink)

    col_bytes = L.wbytes(kind) // COLS

    def seq(ar, wb, vp, *hs):
        wp, oc = hs[:COLS], hs[COLS:]
        gw = TaskGroup()
        for col in range(COLS):
            wp[col].fill(wb, group=gw, offset=L.HEADB + col * col_bytes, sizes=[1, 1, 1, col_bytes], strides=[0, 0, 0, 1],
                         transfer_len=col_bytes)
        for step in L.KINDS[kind]["steps"]:
            g = TaskGroup()
            for op, *a in step:
                if op == "fill":  # broadcast n words
                    buf, off, n = a
                    b = 4 if buf == "w" else 1  # the weight buffer's type is bytes
                    vp.fill(wb if b == 4 else ar, group=g, offset=off * b, sizes=[1, 1, 1, n * b], strides=[0, 0, 0, 1],
                            transfer_len=n * b)
                    continue
                off, per, blocks, stride = a  # per words from each core, core-major; blocks of that, a stride apart
                sizes, strides = ([1, blocks, CORES, ROWS], [0, stride, ROWS, 1]) if per == ROWS else (
                    [1, per // ROWS, CORES, ROWS], [0, ROWS, per, 1])
                for col in range(COLS):
                    oc[col].drain(ar, wait=True, group=g, offset=off + col * CORES * per, sizes=sizes, strides=strides,
                                  transfer_len=per * blocks * CORES)
            g.finish()
        gw.finish()

    rt = Runtime(seq, [ty(L.ARENA), ty(L.HEADB + COLS * col_bytes, np.uint8), vin.prod(), *[f.prod() for f in wsrc],
                       *[f.cons() for f in osink]])
    return Program(iron.get_current_device(), rt, workers=workers).resolve_program()


def make_plan(bdir, nt, spec="plamo3"):
    out = Path(bdir) / "plan.json"
    out.parent.mkdir(parents=True, exist_ok=True)
    out.write_text(subprocess.run(["ruby", str(PLANNER), spec, str(nt)], check=True, stdout=subprocess.PIPE,
                                  text=True).stdout)
    L = Plan(out)
    (out.parent / "maps.h").write_text(L.p["maps"])  # rows_chain.cc includes it
    return L


def build(bdir, nt=16, kinds=None, spec="plamo3"):
    import aie.iron as iron
    from aie.iron import CompileTime, In

    @iron.jit
    def rchain(arena: In, wts: In, *, plan: CompileTime[str], kind: CompileTime[str]):
        return design(Plan(plan), kind)
    L = make_plan(bdir, nt, spec)
    for kind in kinds or L.KINDS:
        out = Path(bdir) / kind
        shutil.rmtree(out, ignore_errors=True)  # IRON keeps the kernels' objects there when only their source changed
        out.mkdir()
        rchain.specialize(plan=L.path, kind=kind).compile(xclbin_path=out / "final.xclbin", inst_path=out / "insts.bin")
