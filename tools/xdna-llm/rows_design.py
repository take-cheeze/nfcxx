#!/usr/bin/env python3
"""Fused multi-row chain on XDNA2: chain_design.py's layer launch for 16 tokens (prompt and draft-tree passes) or 32
(bulk translation), xclbins of their own.  The host does the attention between launches; a launch runs (attention
output) -> o -> norm/residual -> gate_up -> SwiGLU -> down -> norm/residual -> the next layer's input norm -> its qkv
(or the final norm and the LM head).

All 32 cores split every matrix by rows, core-major.  One core cannot hold 16 tokens' vectors, so each keeps its own 80
rows of the residual stream; an rms needs every core's sum of squares: the sums (16 floats a core for 16 tokens, one
broadcast piece) go through DDR and back.  Inputs of a GEMM are broadcast a K slice (512 or 256 columns) at a time.  A
launch loads the residual stream and leaves the new one in DDR, so launches of several passes can interleave.

A core has 64 KB: its accumulators take 20-21.5 KB, so gate_up and the LM head run in parts, each with the input
broadcast again.

Kinds: rfirst (h -> norm -> qkv), rmid, rlast (the LM head)."""
import shutil
from pathlib import Path
import numpy as np
import aie.iron as iron
from aie.iron import Buffer, CompileTime, ExternalFunction, In, ObjectFifo, Program, Runtime, Worker
from aie.iron.controlflow import range_
from aie.iron.dataflow import ObjectFifoLink
from aie.iron.device import Tile
from aie.iron.runtime import TaskGroup
from chain_design import ATTN, COLS, CORES, HID, INTER, NCORE, PIECE, QKV, ROWS, VOCAB

HERE = Path(__file__).parent
GH, NCOL = 5, NCORE * ROWS  # groups of a HID vector a core owns
HP = lambda nt: HID * nt // PIECE
GP = 4 * HID // PIECE  # pieces of the four gains
HEADB = (1 + GP) * PIECE * 4  # the weight buffer starts with the config piece and the gains
KINDS = ("rfirst", "rmid", "rlast")


class Layout:
    """the sizes for NT rows a launch: a K slice's columns, gate_up's and the LM head's parts, the arena, the kinds"""

    def __init__(self, nt):
        self.NT, self.HEADB = nt, HEADB
        self.KC, self.GU_PARTS, self.HEAD_PARTS = {16: (512, 2, 10), 32: (256, 4, 21)}[nt]
        self.CODEB = ROWS * self.KC // 2
        self.CHUNKB = self.CODEB + ROWS * 4
        self.GH, self.G_GU, self.G_QKV = GH, 40 // self.GU_PARTS, 8  # groups a core
        self.G_HEAD = VOCAB // self.HEAD_PARTS // NCOL
        self.GA = max(self.G_GU, self.G_HEAD)  # groups of accumulators
        self.NK_H, self.NK_O, self.NK_D = HID // self.KC, ATTN // self.KC, INTER // self.KC
        self.SP = nt // 16  # pieces of every core's sums
        self.SLP = self.KC * nt // 2 // PIECE  # pieces of a K slice
        self.XSL = self.KC * nt * 2 * 9 // 8 // 4  # fp32 words of a K slice as bfp16 hi + lo (rows_chain.cc)
        self.xw = xw = lambda k: k * nt // 2  # fp32 words of a GEMM's bf16 input
        # arena (fp32 words): the residual stream (in and out), scratch, output
        self.A_H = 0                                  # [160 groups][NT tokens][16]
        self.A_XO = self.A_H + HP(nt) * PIECE         # attention output, GEMM input order
        self.A_P = self.A_XO + xw(ATTN)               # four rounds of sums
        self.A_XG = self.A_P + 4 * self.SP * PIECE
        self.A_XD = self.A_XG + xw(HID)
        self.A_XQ = self.A_XD + xw(INTER)
        self.A_Y = self.A_XQ + xw(HID)                # q/k/v, or the LM head's parts: [group][NT tokens][16]
        self.ARENA = self.A_Y + VOCAB * nt
        self.KINDS = {"rfirst": (0, 1, self.G_QKV), "rmid": (1, 1, self.G_QKV),
                      "rlast": (1, self.HEAD_PARTS, self.G_HEAD)}  # (layer, parts, groups)

    def wbytes(self, do_a, parts, glast):
        n = parts * glast * self.NK_H
        if do_a:
            n += GH * self.NK_O + self.GU_PARTS * self.G_GU * self.NK_H + GH * self.NK_D
        return n * NCORE * self.CHUNKB

    def pack_head(self, kind, gains):
        """the config piece and the gains (post_mixer, pre_mlp, post_mlp, next norm; [2560] each), core-major"""
        d, p, g = self.KINDS[kind]
        cfg = np.zeros(PIECE, np.int32)
        # (layer, parts, groups, objects; the first half that runs, the GEMMs' k slices, gate_up's parts)
        cfg[:9] = d, p, g, g * self.NT, 1 - d, self.NK_O, self.NK_D, self.GU_PARTS * d, 0
        v = np.stack(gains).reshape(4, NCORE, -1).transpose(1, 0, 2).astype(np.float32)
        return np.concatenate([cfg.view(np.uint8), np.ascontiguousarray(v).reshape(-1).view(np.uint8)])

    def gu_order(self, part):
        """a part of gate_up's rows: each core's groups alternate 16 gate rows and the same 16 up rows"""
        r = np.arange(INTER).reshape(NCORE, self.GU_PARTS, -1, ROWS)[:, part].reshape(-1, ROWS)
        return np.stack([r, r + INTER], 1).reshape(-1)

    def pack(self, q, s, order=None):
        """int4 codes q [n, k], row scales s -> [col][bytes]: chunks [kc][g][core] of [KC / 8 k blocks][2 halves of 8
        rows][8 rows][8 k] nibbles and the 16 scales"""
        if order is not None:
            q, s = q[order], s[order]
        n, k = q.shape
        G, NK, KC = n // NCOL, k // self.KC, self.KC
        u = (q.astype(np.int8) & 15).astype(np.uint8)
        b = (u[:, 0::2] | (u[:, 1::2] << 4)).reshape(COLS, CORES, G, 2, 8, NK, KC // 8, 4)
        b = b.transpose(0, 5, 2, 1, 6, 3, 4, 7).reshape(COLS, NK, G, CORES, self.CODEB)
        sc = np.ascontiguousarray(s.astype(np.float32)).view(np.uint8).reshape(COLS, CORES, G, ROWS * 4)
        sc = np.broadcast_to(sc.transpose(0, 2, 1, 3)[:, None], (COLS, NK, G, CORES, ROWS * 4))
        return np.concatenate([b, sc], -1).reshape(COLS, -1)


@iron.jit
def rchain(arena: In, wts: In, *, nt: CompileTime[int], do_a: CompileTime[int], parts: CompileTime[int], glast: CompileTime[int]):
    f32, i32, L = np.float32, np.int32, Layout(nt)
    ty = lambda n, t=f32: np.ndarray[(n,), np.dtype[t]]
    piece_ty, c_ty, o_ty = ty(PIECE), ty(L.CHUNKB, np.uint8), ty(ROWS)
    # one buffer: accumulators, this core's residual stream, its gains (rows_chain.cc's M_H, M_GB)
    M_H = L.GA * L.NT * ROWS
    M_GB = M_H + GH * L.NT * ROWS
    m_ty, x_ty, st_ty, cfg_ty = ty(M_GB + 4 * GH * ROWS), ty(L.XSL), ty(L.NT), ty(16, i32)
    src = str(HERE / "kernels/rows_chain.cc")

    def K(name, args):
        return ExternalFunction(f"{name.lower()}_c", source_file=src, arg_types=args,
                                compile_flags=[f"-DK_{name}", f"-DNT={nt}", f"-DKC={L.KC}", f"-DGA={L.GA}"])

    kerns = [K("RCFG", [piece_ty, cfg_ty]), K("PICK", [piece_ty, m_ty, i32, i32, i32, i32]),
             K("LDXS", [piece_ty, x_ty, i32]), K("GEMMS", [c_ty, x_ty, m_ty, i32, i32, i32]),
             K("PSS", [m_ty, o_ty, i32, i32]), K("RMSI", [piece_ty, st_ty, i32]), K("RESR", [m_ty, st_ty, i32]),
             K("NXR", [m_ty, st_ty, i32, i32]), K("SILR", [m_ty, i32]), K("EMX", [m_ty, o_ty, i32, i32]),
             K("EMR", [m_ty, o_ty, i32])]

    def core_fn(vin, wf, of, cfg, m, x, st, k_cfg, k_pick, k_ldxs, k_gemm, k_pss, k_rms, k_res, k_nx, k_sil, k_emx, k_emr,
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

        def gemm(groups, nk):
            for kc in range_(nk):
                pieces(L.SLP, lambda p, i: k_ldxs(p, x, i))
                for g in range_(groups):
                    w = wf.acquire(1)
                    k_gemm(w, x, m, kc, nk, g)
                    wf.release(1)

        def rms(off):
            emit(L.SP, lambda o, i: k_pss(m, o, off, i))
            pieces(L.SP, lambda p, i: k_rms(p, st, i))

        def residual(half):
            rms(0)
            k_res(m, st, half)

        def norm_x(half):
            rms(M_H)
            for g in range_(GH):
                k_nx(m, st, g, half)
                emit(L.NT // 2, lambda o, j: k_emx(m, o, g, j))

        pieces(1, lambda p, i: k_cfg(p, cfg))
        pieces(GP, lambda p, i: k_pick(p, m, M_GB, i, core, 4 * GH * ROWS))
        pieces(HP(nt), lambda p, i: k_pick(p, m, M_H, i, core, GH * L.NT * ROWS))
        # the attention's half of the layer, then the MLP's: one loop, for the program memory's sake
        for h in range_(cfg[4], 2):
            for _ in range_(cfg[0]):
                gemm(GH, cfg[h + 5])
                residual(h)
            norm_x(h)
            for _ in range_(cfg[h + 7]):
                gemm(L.G_GU, L.NK_H)
                for g in range_(0, L.G_GU, 2):
                    k_sil(m, g)
                    emit(L.NT // 2, lambda o, j: k_emx(m, o, g, j))
        for _ in range_(cfg[1]):
            gemm(cfg[2], L.NK_H)
            emit(cfg[3], lambda o, i: k_emr(m, o, i))
        emit(GH * L.NT, lambda o, i: k_emr(m, o, i), start=M_H // ROWS)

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
                                  tile=Tile(col, 2 + i), stack_size=0xB00))
        wsrc.append(s)
        osink.append(sink)

    col_bytes = L.wbytes(do_a, parts, glast) // COLS

    def seq(ar, wb, vp, *hs):
        wp, oc = hs[:COLS], hs[COLS:]

        def fill(g, off, n):
            vp.fill(ar, group=g, offset=off, sizes=[1, 1, 1, n], strides=[0, 0, 0, 1], transfer_len=n)

        def drain(g, off, per):
            """per floats a core, core-major"""
            for col in range(COLS):
                oc[col].drain(ar, wait=True, group=g, offset=off + col * CORES * per, sizes=[1, per // ROWS, CORES, ROWS],
                              strides=[0, ROWS, per, 1], transfer_len=per * CORES)

        def sums(g, off):
            """[SP][core][16]: a piece for 16 tokens"""
            for col in range(COLS):
                oc[col].drain(ar, wait=True, group=g, offset=off + col * CORES * ROWS, sizes=[1, L.SP, CORES, ROWS],
                              strides=[0, PIECE, ROWS, 1], transfer_len=L.SP * CORES * ROWS)

        gw = TaskGroup()
        for col in range(COLS):
            wp[col].fill(wb, group=gw, offset=HEADB + col * col_bytes, sizes=[1, 1, 1, col_bytes], strides=[0, 0, 0, 1],
                         transfer_len=col_bytes)
        # each step: broadcast something, get what the cores make of it
        S = lambda i: L.A_P + i * L.SP * PIECE
        steps = [(S(3), L.SP * PIECE, L.A_XQ, L.xw(HID))]
        if do_a:
            steps = [(S(0), L.SP * PIECE, S(1), 0), (S(1), L.SP * PIECE, L.A_XG, L.xw(HID)),
                     (L.A_XG, L.xw(HID), L.A_XD, L.xw(INTER)), (L.A_XD, L.xw(INTER), S(2), 0), (S(2), L.SP * PIECE, S(3), 0)] + steps
        g = TaskGroup()
        vp.fill(wb, group=g, offset=0, sizes=[1, 1, 1, HEADB], strides=[0, 0, 0, 1], transfer_len=HEADB)
        fill(g, L.A_H, HP(nt) * PIECE + (L.xw(ATTN) if do_a else 0))  # residual stream (, attention output)
        sums(g, S(0 if do_a else 3))
        g.finish()
        for src_, n, dst, m in steps:
            g = TaskGroup()
            for _ in range(L.GU_PARTS if src_ == L.A_XG else 1):
                fill(g, src_, n)
            drain(g, dst, m // NCORE) if m else sums(g, dst)
            g.finish()
        g = TaskGroup()
        for j in range(parts):
            fill(g, L.A_XQ, L.xw(HID))
            drain(g, L.A_Y + j * glast * NCORE * ROWS * L.NT, glast * ROWS * L.NT)
            g.finish()
            g = TaskGroup()
        drain(g, L.A_H, GH * L.NT * ROWS)
        g.finish()
        gw.finish()

    rt = Runtime(seq, [ty(L.ARENA), ty(HEADB + COLS * col_bytes, np.uint8), vin.prod(), *[f.prod() for f in wsrc],
                       *[f.cons() for f in osink]])
    return Program(iron.get_current_device(), rt, workers=workers).resolve_program()


def build(bdir, nt=16, kinds=None):
    for kind in kinds or KINDS:
        out = Path(bdir) / kind
        shutil.rmtree(out, ignore_errors=True)  # IRON keeps the kernels' objects there when only their source changed
        out.mkdir(parents=True)
        d, p, g = Layout(nt).KINDS[kind]
        rchain.specialize(nt=nt, do_a=d, parts=p, glast=g).compile(xclbin_path=out / "final.xclbin",
                                                                   inst_path=out / "insts.bin")
