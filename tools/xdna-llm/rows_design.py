#!/usr/bin/env python3
"""Fused multi-row chain on XDNA2: chain_design.py's layer launch for 16 tokens (prompt and draft-tree passes), an xclbin
of its own.  The host does the attention between launches; a launch runs (attention output) -> o -> norm/residual ->
gate_up -> SwiGLU -> down -> norm/residual -> the next layer's input norm -> its qkv (or the final norm and the LM head).

All 32 cores split every matrix by rows, core-major.  One core cannot hold 16 tokens' vectors, so each keeps its own 80
rows of the residual stream; an rms needs every core's sum of squares: the 32 sums (16 floats a core, one broadcast
piece) go through DDR and back.  Inputs of a GEMM are broadcast a 512-wide slice at a time.  A launch loads the
residual stream and leaves the new one in DDR, so launches of several passes can interleave.

A core has 64 KB: its accumulators take 21.5 KB, so gate_up runs as two halves of its rows and the LM head as 10 parts,
each with the input broadcast again.

Kinds: rfirst (h -> norm -> qkv), rmid, rlast (the LM head)."""
from pathlib import Path
import numpy as np
import aie.iron as iron
from aie.iron import Buffer, CompileTime, ExternalFunction, In, ObjectFifo, Program, Runtime, Worker
from aie.iron.controlflow import range_
from aie.iron.dataflow import ObjectFifoLink
from aie.iron.device import Tile
from aie.iron.runtime import TaskGroup
from chain_design import ATTN, CHUNKB, CODEB, COLS, CORES, HID, INTER, KC, NCORE, PIECE, QKV, ROWS, VOCAB

HERE = Path(__file__).parent
NT, GU_PARTS, HEAD_PARTS = 16, 2, 10
GH, G_GU, G_QKV, G_HEAD = 5, 40 // GU_PARTS, 8, VOCAB // HEAD_PARTS // (NCORE * ROWS)  # groups a core
NK_H, NK_O, NK_D = HID // KC, ATTN // KC, INTER // KC
HP, GP = HID * NT // PIECE, 4 * HID // PIECE  # pieces of the residual stream, of the four gains
xw = lambda k: k * NT // 2  # fp32 words of a GEMM's bf16 input
SLP = KC * NT // 2 // PIECE  # pieces of a K slice
XSL = KC * NT * 2 * 9 // 8 // 4  # fp32 words of a K slice as bfp16 hi + lo (rows_chain.cc)
# arena (fp32 words): the residual stream (in and out), scratch, output
A_H = 0                           # [160 groups][16 tokens][16]
A_XO = A_H + HP * PIECE           # attention output, GEMM input order
A_P = A_XO + xw(ATTN)             # four rounds of sums
A_XG = A_P + 4 * PIECE
A_XD = A_XG + xw(HID)
A_XQ = A_XD + xw(INTER)
A_Y = A_XQ + xw(HID)              # q/k/v, or the LM head's parts: [group][16 tokens][16]
ARENA = A_Y + VOCAB * NT
HEADB = (1 + GP) * PIECE * 4      # the weight buffer starts with the config piece and the gains
KINDS = {"rfirst": (0, 1, G_QKV), "rmid": (1, 1, G_QKV), "rlast": (1, HEAD_PARTS, G_HEAD)}  # (layer, parts, groups)


@iron.jit
def rchain(arena: In, wts: In, *, do_a: CompileTime[int], parts: CompileTime[int], glast: CompileTime[int]):
    f32, i32 = np.float32, np.int32
    ty = lambda n, t=f32: np.ndarray[(n,), np.dtype[t]]
    piece_ty, c_ty, o_ty = ty(PIECE), ty(CHUNKB, np.uint8), ty(ROWS)
    # one buffer: accumulators, this core's residual stream, its gains (rows_chain.cc's M_H, M_GB)
    assert max(G_GU, G_HEAD) == 21
    M_H = G_HEAD * NT * ROWS
    M_GB = M_H + GH * NT * ROWS
    m_ty, x_ty, st_ty, cfg_ty = ty(M_GB + 4 * GH * ROWS), ty(XSL), ty(16), ty(16, i32)
    src = str(HERE / "kernels/rows_chain.cc")

    def K(name, args):
        return ExternalFunction(f"{name.lower()}_c", source_file=src, arg_types=args, compile_flags=[f"-DK_{name}"])

    kerns = [K("RCFG", [piece_ty, cfg_ty]), K("PICK", [piece_ty, m_ty, i32, i32, i32, i32]),
             K("LDXS", [piece_ty, x_ty, i32]), K("GEMMS", [c_ty, x_ty, m_ty, i32, i32, i32]),
             K("PSS", [m_ty, o_ty, i32]), K("RMSI", [piece_ty, st_ty]), K("RESR", [m_ty, st_ty, i32]),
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
                pieces(SLP, lambda p, i: k_ldxs(p, x, i))
                for g in range_(groups):
                    w = wf.acquire(1)
                    k_gemm(w, x, m, kc, nk, g)
                    wf.release(1)

        def rms(off):
            emit(1, lambda o, i: k_pss(m, o, off))
            pieces(1, lambda p, i: k_rms(p, st))

        def residual(gi):
            rms(0)
            k_res(m, st, gi)

        def norm_x(gi):
            rms(M_H)
            for g in range_(GH):
                k_nx(m, st, g, gi)
                emit(NT // 2, lambda o, j: k_emx(m, o, g, j))

        pieces(1, lambda p, i: k_cfg(p, cfg))
        pieces(GP, lambda p, i: k_pick(p, m, M_GB, i, core, 4 * GH * ROWS))
        pieces(HP, lambda p, i: k_pick(p, m, M_H, i, core, GH * NT * ROWS))
        for _ in range_(cfg[0]):
            gemm(GH, NK_O)
            residual(0)
            norm_x(1)
            for _ in range_(GU_PARTS):
                gemm(G_GU, NK_H)
                for g in range_(0, G_GU, 2):
                    k_sil(m, g)
                    emit(NT // 2, lambda o, j: k_emx(m, o, g, j))
            gemm(GH, NK_D)
            residual(2)
        norm_x(3)
        for _ in range_(cfg[1]):
            gemm(cfg[2], NK_H)
            emit(cfg[3], lambda o, i: k_emr(m, o, i))
        emit(GH * NT, lambda o, i: k_emr(m, o, i), start=M_H // ROWS)

    vin = ObjectFifo(piece_ty, depth=3, name="vin")
    workers, wsrc, osink = [], [], []
    for col in range(COLS):
        s = ObjectFifo(ty(CHUNKB * CORES, np.uint8), depth=2, name=f"w{col}")
        cw = [ObjectFifo(c_ty, depth=2, name=f"w{col}_{i}") for i in range(CORES)]
        ObjectFifoLink(s.cons(), [f.prod() for f in cw], dst_offsets=[i * CHUNKB for i in range(CORES)])
        co = [ObjectFifo(o_ty, depth=2, name=f"o{col}_{i}") for i in range(CORES)]
        sink = ObjectFifo(ty(ROWS * CORES), depth=2, name=f"o{col}")
        ObjectFifoLink([f.cons() for f in co], sink.prod(), src_offsets=[i * ROWS for i in range(CORES)])
        for i in range(CORES):
            c = col * CORES + i
            bufs = [Buffer(t, name=f"{n}{c}") for n, t in (("cfg", cfg_ty), ("m", m_ty), ("x", x_ty), ("st", st_ty))]
            workers.append(Worker(core_fn, fn_args=[vin.cons(depth=3), cw[i].cons(), co[i].prod(), *bufs, *kerns, c],
                                  tile=Tile(col, 2 + i), stack_size=0x800))
        wsrc.append(s)
        osink.append(sink)

    col_bytes = wbytes(do_a, parts, glast) // COLS

    def seq(ar, wb, vp, *hs):
        wp, oc = hs[:COLS], hs[COLS:]

        def fill(g, off, n):
            vp.fill(ar, group=g, offset=off, sizes=[1, 1, 1, n], strides=[0, 0, 0, 1], transfer_len=n)

        def drain(g, off, per):
            """per floats a core, core-major"""
            for col in range(COLS):
                oc[col].drain(ar, wait=True, group=g, offset=off + col * CORES * per, sizes=[1, per // ROWS, CORES, ROWS],
                              strides=[0, ROWS, per, 1], transfer_len=per * CORES)

        gw = TaskGroup()
        for col in range(COLS):
            wp[col].fill(wb, group=gw, offset=HEADB + col * col_bytes, sizes=[1, 1, 1, col_bytes], strides=[0, 0, 0, 1],
                         transfer_len=col_bytes)
        # each step: broadcast something, get what the cores make of it
        steps = [(A_P + 3 * PIECE, PIECE, A_XQ, xw(HID))]
        if do_a:
            steps = [(A_P, PIECE, A_P + PIECE, PIECE), (A_P + PIECE, PIECE, A_XG, xw(HID)), (A_XG, xw(HID), A_XD, xw(INTER)),
                     (A_XD, xw(INTER), A_P + 2 * PIECE, PIECE), (A_P + 2 * PIECE, PIECE, A_P + 3 * PIECE, PIECE)] + steps
        g = TaskGroup()
        vp.fill(wb, group=g, offset=0, sizes=[1, 1, 1, HEADB], strides=[0, 0, 0, 1], transfer_len=HEADB)
        fill(g, A_H, HP * PIECE + (xw(ATTN) if do_a else 0))  # residual stream (, attention output)
        drain(g, A_P if do_a else A_P + 3 * PIECE, ROWS)
        g.finish()
        for src_, n, dst, m in steps:
            g = TaskGroup()
            for _ in range(GU_PARTS if src_ == A_XG else 1):
                fill(g, src_, n)
            drain(g, dst, m // NCORE)
            g.finish()
        g = TaskGroup()
        for j in range(parts):
            fill(g, A_XQ, xw(HID))
            drain(g, A_Y + j * glast * NCORE * ROWS * NT, glast * ROWS * NT)
            g.finish()
            g = TaskGroup()
        drain(g, A_H, GH * NT * ROWS)
        g.finish()
        gw.finish()

    rt = Runtime(seq, [ty(ARENA), ty(HEADB + COLS * col_bytes, np.uint8), vin.prod(), *[f.prod() for f in wsrc],
                       *[f.cons() for f in osink]])
    return Program(iron.get_current_device(), rt, workers=workers).resolve_program()


def wbytes(do_a, parts, glast):
    n = parts * glast * NK_H + (GH * NK_O + GU_PARTS * G_GU * NK_H + GH * NK_D if do_a else 0)
    return n * NCORE * CHUNKB


def pack_head(kind, gains):
    """the config piece and the gains (post_mixer, pre_mlp, post_mlp, next norm; [2560] each), core-major"""
    d, p, g = KINDS[kind]
    cfg = np.zeros(PIECE, np.int32)
    cfg[:4] = d, p, g, g * NT
    v = np.stack(gains).reshape(4, NCORE, -1).transpose(1, 0, 2).astype(np.float32)
    return np.concatenate([cfg.view(np.uint8), np.ascontiguousarray(v).reshape(-1).view(np.uint8)])


def gu_order(part):
    """a part of gate_up's rows: each core's groups alternate 16 gate rows and the same 16 up rows"""
    r = np.arange(INTER).reshape(NCORE, GU_PARTS, -1, ROWS)[:, part].reshape(-1, ROWS)
    return np.stack([r, r + INTER], 1).reshape(-1)


def pack(q, s, order=None):
    """int4 codes q [n, k], row scales s -> [col][bytes]: chunks [kc][g][core] of [64 k blocks][2 halves of 8 rows]
    [8 rows][8 k] nibbles and the 16 scales"""
    if order is not None:
        q, s = q[order], s[order]
    n, k = q.shape
    G, NK = n // (NCORE * ROWS), k // KC
    u = (q.astype(np.int8) & 15).astype(np.uint8)
    b = (u[:, 0::2] | (u[:, 1::2] << 4)).reshape(COLS, CORES, G, 2, 8, NK, KC // 8, 4).transpose(0, 5, 2, 1, 6, 3, 4, 7)
    b = b.reshape(COLS, NK, G, CORES, CODEB)
    sc = np.ascontiguousarray(s.astype(np.float32)).view(np.uint8).reshape(COLS, CORES, G, ROWS * 4).transpose(0, 2, 1, 3)
    sc = np.broadcast_to(sc[:, None], (COLS, NK, G, CORES, ROWS * 4))
    return np.concatenate([b, sc], -1).reshape(COLS, -1)


def build(bdir, kinds=None):
    for kind in kinds or KINDS:
        out = Path(bdir) / kind
        out.mkdir(parents=True, exist_ok=True)
        d, p, g = KINDS[kind]
        rchain.specialize(do_a=d, parts=p, glast=g).compile(xclbin_path=out / "final.xclbin", inst_path=out / "insts.bin")
