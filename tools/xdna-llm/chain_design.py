#!/usr/bin/env python3
"""Fused PLaMo 3 decode chain on XDNA2: one launch runs a layer's attention -> o -> norm/residual -> gate_up -> SwiGLU
-> down -> norm/residual -> the next layer's input norm -> its qkv (or the final norm and the LM head).  A token's
25 launches queue up front: each reads its block of one buffer and writes the next launch's inputs into the next.

Columns 0-5 run 4 GEMV cores, columns 6-7 run 2 GEMV cores and 2 attention cores (one per KV head; a program of their
own, kernels/attn.cc).  Every matrix splits evenly by column, then by the column's GEMV cores (core-major rows).  Each
column streams its cores' weight chunks (16 rows x 512 int4 + 16 fp32 row scales = 4160 B) shim -> memtile -> split.
Vectors go through an fp32 arena in DDR: cores emit their row slices (16 floats an object, joined per column), the
runtime sequence drains them, then broadcasts whole vectors back (512-float pieces), and every GEMV core does the
norms redundantly.

Launch kinds (one xclbin; core programs read their loop counts from the first piece, the kind's config):
  first: h (embedding) -> pre_mixer norm -> qkv
  mid / midf: attention (local / full window) -> o ... -> next layer's qkv
  last: attention -> o ... -> final norm -> head
  midh / lasth: mid / last with the attention output from the host (--host-attn)
  rows_<shape>: one matrix for 8 tokens (prompt and verify passes; see kernels/chain.cc), so that the decoder never
         switches between hardware contexts (~4 ms each way)
"""
from pathlib import Path
import numpy as np
import aie.iron as iron
from aie.iron import Buffer, CompileTime, ExternalFunction, In, ObjectFifo, Program, Runtime, Worker
from aie.iron.controlflow import range_
from aie.iron.dataflow import ObjectFifoLink
from aie.iron.device import Tile
from aie.iron.runtime import TaskGroup

HERE = Path(__file__).parent
COLS, CORES, NCORE = 8, 4, 32
ROWS, KC = 16, 512
CODEB = ROWS * KC // 2
CHUNKB = CODEB + ROWS * 4
PIECE = 512
HID, INTER, QKV, ATTN = 2560, 10240, 4096, 3072
XMAX = INTER

# arena (fp32 words); triples [O, H, GPM] and [D, H1, GPOST] are HID apart
A_CFG, A_ATT = 0, 512
A_O = A_ATT + ATTN // 2
A_H, A_GPM = A_O + HID, A_O + 2 * HID
A_GPRE = A_O + 3 * HID
A_ACT = A_GPRE + HID
A_D = A_ACT + INTER
A_H1, A_GPOST = A_D + HID, A_D + 2 * HID
A_GNEXT = A_D + 3 * HID
A_H2 = A_GNEXT + HID
A_LAST = A_H2 + HID
# the next layer's q/k/v, regrouped per KV head j at A_QKV + j*BJ: q of its 6 heads [768], k [128], v [128], then the
# layer's q and k norm gains [128] each (written once): an attention core's record (two 4096 B objects; the second
# runs on past the gains)
BJ = 1280
A_QKV = A_LAST + 107520
# multi-row mode: x slices (up to 20 K slices of 2048 floats) and the outputs [n/16][8 tokens][16 rows]
NT = 8
A_X = A_QKV + 4 * BJ + 1024
A_Y = A_X + (INTER // KC) * KC * NT // 2
ARENA = A_Y + 2 * INTER * NT
# Decode launches use one buffer of blocks (one each per launch, 64 KiB aligned) and get a view of two: their own
# (config-free: gains, inputs, scratch) and the next one, where they write the next launch's inputs (h, q/k/v) or the
# logits.  25 launches then queue up front with no host work in between.
BLOCK = (ARENA * 4 + 0xFFFF) // 0x10000 * 0x10000
BLOCKW = BLOCK // 4
# KV cache, per layer: [KV head][block of KB positions][k [64 dim pairs][KB][2], v [KB][128]] bf16 (MAXLEN positions
# + one block); sizes and offsets in fp32 words (bf16 pairs).  A block is the attention FIFO's two 4096 B objects;
# k's layout makes an attention core's vector 16 positions x a dim pair (scores without lane reductions).
NKV, HD, MAXLEN = 4, 128, 4096
KB = 16
NB = MAXLEN // KB + 1
KVB = KB * HD
CACHE = NKV * NB * KVB
# multi-row shapes (rows, k): the LM head in 6 launches
VOCAB, HEAD_PARTS = 107520, 6
SHAPES = {"qkv": (QKV, HID), "o": (HID, ATTN), "gu": (2 * INTER, HID), "d": (HID, INTER),
          "head": (VOCAB // HEAD_PARTS, HID)}

# Core roles: columns 0-5 run 4 GEMV cores; columns 6 and 7 run 2 (rows 2-3; twice the rows each, the GEMV inner loop
# is ~4x faster than a core's share of the stream) and 2 attention cores (rows 4-5, one per KV head, a program of their
# own).  A matrix splits evenly by column (n/8 rows each), then by the column's GEMV cores; the multi-row mode keeps
# all 32 cores (the attention cores fed through channels of their own: that kernel has no headroom).
GC = [4, 4, 4, 4, 4, 4, 2, 2]
NQH = 6  # query heads a KV head
ATT = [(6, 2), (6, 3), (7, 2), (7, 3)]
NATT = len(ATT)


def mul(col):
    return CORES // GC[col]


# matrices of a mid/last launch for a 4-GEMV-core column's core: (groups per core, k chunks); x mul(col)
G_O, NK_O = HID // (NCORE * ROWS), ATTN // KC          # 5, 6
G_GU, NK_GU = 2 * INTER // (NCORE * ROWS), HID // KC    # 40, 5
G_D, NK_D = HID // (NCORE * ROWS), INTER // KC          # 5, 20
NK_LAST = HID // KC                                      # 5
SLICE = HID // NCORE                                     # 80 rows of a HID vector per core (x mul)


def chunks_per_col(do_a, g_last):
    n = g_last * NK_LAST
    if do_a:
        n += G_O * NK_O + G_GU * NK_GU + G_D * NK_D
    return n * CORES


def rows_core(col, i):
    """multi-row mode: the core's index in the 32-way split (rows [c*G*16, (c+1)*G*16))"""
    return col * CORES + i


# launch kinds of a decode step: (doA, G_last, attention on the NPU); the per-token buffer holds each one's config
# piece (CFGN words, the attention header at 32, its rope table at 64)
KINDS = {"first": (0, 8, 0), "mid": (1, 8, 1), "midf": (1, 8, 1), "last": (1, 210, 1), "midh": (1, 8, 0),
         "lasth": (1, 210, 0)}
TOKK = {k: i for i, k in enumerate(KINDS)}
TOKW = len(KINDS) * PIECE
PATCHED = ("mid", "midf", "last")  # instruction streams patched per token (the cache fill and the k/v write)
KVP0 = (1, 2, 5, 3)  # (first block, blocks, the position's block, its slot) they are built with


@iron.jit
def chain(arena: In, wts: In, cache: In, tok: In, *, do_a: CompileTime[int], g_last: CompileTime[int],
          rows: CompileTime[str] = "", att: CompileTime[int] = 0, tokk: CompileTime[int] = 0,
          kv_lo: CompileTime[int] = KVP0[0], kv_nobj: CompileTime[int] = KVP0[1],
          kv_blk: CompileTime[int] = KVP0[2], kv_cur: CompileTime[int] = KVP0[3]):
    f32 = np.float32
    piece_ty = np.ndarray[(PIECE,), np.dtype[f32]]
    c_ty = np.ndarray[(CHUNKB,), np.dtype[np.uint8]]
    c4_ty = np.ndarray[(CODEB,), np.dtype[np.uint8]]
    o_ty = np.ndarray[(ROWS,), np.dtype[f32]]
    xin_ty = np.ndarray[(XMAX,), np.dtype[np.uint16]]
    h_ty = np.ndarray[(HID,), np.dtype[f32]]
    st_ty = np.ndarray[(16,), np.dtype[f32]]
    cfg_ty = np.ndarray[(CFGN,), np.dtype[np.int32]]
    i32 = np.int32
    src = str(HERE / "kernels/chain.cc")

    def K(name, args):
        return ExternalFunction(f"{name.lower()}_c", source_file=src, arg_types=args, compile_flags=[f"-DK_{name}"])

    k_gemv = K("GEMV", [c_ty, xin_ty, o_ty, st_ty, i32, i32])
    k_silu = K("SILU", [o_ty, o_ty])
    k_cfg = K("CFG", [piece_ty, cfg_ty])
    k_ldbf = K("LDBF", [piece_ty, xin_ty, st_ty, i32])
    k_ldf = K("LDF", [piece_ty, xin_ty, st_ty, i32])
    k_ss = K("SS", [piece_ty, h_ty, st_ty, i32, i32])
    k_res = K("RES", [piece_ty, h_ty, st_ty, i32])
    k_nx = K("NX", [piece_ty, h_ty, xin_ty, st_ty, i32])
    k_emit = K("EMIT", [h_ty, o_ty, i32, i32])
    k_gemmr = K("GEMMR", [c_ty, h_ty, xin_ty, i32, i32])
    k_ldx = K("LDX", [piece_ty, h_ty, i32])
    k_emitr = K("EMITR", [xin_ty, o_ty, i32, i32])
    kerns = [k_gemv, k_silu, k_cfg, k_ldbf, k_ldf, k_ss, k_res, k_nx, k_emit, k_gemmr, k_ldx, k_emitr]
    asrc_f = str(HERE / "kernels/attn.cc")

    def KA(name, args):
        return ExternalFunction(f"{name.lower()}_c", source_file=asrc_f, arg_types=args,
                                compile_flags=[f"-DK_{name}"])

    k_gemmr4 = ExternalFunction("gemmr4_c", source_file=src, arg_types=[c4_ty, h_ty, xin_ty, i32, i32],
                                compile_flags=["-DK_GEMMR", "-DGEMMR_NAME=gemmr4_c"])
    k_acp = KA("ACP", [piece_ty, h_ty])
    k_ain = KA("AIN", [c4_ty, c4_ty, h_ty])
    qt_ty = np.ndarray[(1024,), np.dtype[np.uint32]]
    k_ablk = KA("ABLK", [c4_ty, c4_ty, h_ty, xin_ty, qt_ty, i32, i32])
    k_aout = KA("AOUT", [h_ty, o_ty, i32])
    akerns = [k_cfg, k_acp, k_ain, k_ablk, k_aout, k_gemmr4, k_ldx, k_emitr]

    def rows_mode(vin, wf, of, cfg, xin, h1, k_gemmr, k_ldx, k_emitr):
        def pieces(n, fn):
            for i in range_(n):
                p = vin.acquire(1)
                fn(p, i)
                vin.release(1)
        for _ in range_(cfg[3]):
            for kc in range_(cfg[5]):
                pieces(4, lambda p, i: k_ldx(p, h1, i))
                for g in range_(cfg[4]):
                    w = wf.acquire(1)
                    k_gemmr(w, h1, xin, kc, g)
                    wf.release(1)
            for g in range_(cfg[4]):
                for t in range_(NT):
                    o = of.acquire(1)
                    k_emitr(xin, o, g, t)
                    of.release(1)

    def core_fn(vin, wf, of, st, cfg, xin, h1, gate, k_gemv, k_silu, k_cfg, k_ldbf, k_ldf, k_ss, k_res, k_nx,
                k_emit, k_gemmr, k_ldx, k_emitr, eidx, m):
        def gemm(groups, nk):
            for g in range_(groups):
                o = of.acquire(1)
                for kc in range_(nk):
                    w = wf.acquire(1)
                    k_gemv(w, xin, o, st, kc, nk)
                    wf.release(1)
                of.release(1)

        def pieces(n, fn):
            for i in range_(n):
                p = vin.acquire(1)
                fn(p, i)
                vin.release(1)

        def triples(n):
            for i in range_(2 * n):  # pieces of 256 o (or d) and their 256 gains: the residual is h1 (see k_res)
                t = vin.acquire(1)
                k_res(t, h1, st, i)
                vin.release(1)

        b = CFG_M if m == 1 else CFG_M + 5  # this core's loop counts: the same code on every GEMV core
        def emit_h():
            for j in range_(cfg[b + 3]):
                o = of.acquire(1)
                k_emit(h1, o, eidx, j)
                of.release(1)

        p = vin.acquire(1)
        k_cfg(p, cfg)
        vin.release(1)
        rows_mode(vin, wf, of, cfg, xin, h1, k_gemmr, k_ldx, k_emitr)
        for _ in range_(cfg[0]):
            pieces(ATTN // 2 // PIECE, lambda p, i: k_ldbf(p, xin, st, i))
            gemm(cfg[b], NK_O)
            pieces(HID // PIECE, lambda p, i: k_ss(p, h1, st, i, 0))
            triples(HID // PIECE)
            emit_h()
            pieces(HID // PIECE, lambda p, i: k_nx(p, h1, xin, st, i))
            for _ in range_(cfg[b + 1]):
                for kc in range_(NK_GU):
                    w = wf.acquire(1)
                    k_gemv(w, xin, gate, st, kc, NK_GU)
                    wf.release(1)
                o = of.acquire(1)
                for kc in range_(NK_GU):
                    w = wf.acquire(1)
                    k_gemv(w, xin, o, st, kc, NK_GU)
                    wf.release(1)
                k_silu(gate, o)
                of.release(1)
            pieces(INTER // PIECE, lambda p, i: k_ldf(p, xin, st, i))
            gemm(cfg[b + 2], NK_D)
            pieces(HID // PIECE, lambda p, i: k_ss(p, h1, st, i, 0))
            triples(HID // PIECE)
        for _ in range_(cfg[1]):
            pieces(HID // PIECE, lambda p, i: k_ss(p, h1, st, i, 1))
        for _ in range_(cfg[6]):  # every chain kind ends with the next matrix
            emit_h()
            pieces(HID // PIECE, lambda p, i: k_nx(p, h1, xin, st, i))
            gemm(cfg[b + 4], NK_LAST)

    # vin pieces after the config piece in each chain kind (an attention core only passes them on)
    VIN_A = ATTN // 2 // PIECE + 2 * (HID // PIECE + 2 * HID // PIECE) + HID // PIECE + INTER // PIECE
    VIN_B, VIN_C = HID // PIECE, HID // PIECE

    def att_fn(vin, af, aof, cfg, xin, h1, qt, k_cfg, k_acp, k_ain, k_ablk, k_aout, k_gemmr4, k_ldx, k_emitr):
        def skip(n):
            for _ in range_(n):
                vin.acquire(1)
                vin.release(1)

        p = vin.acquire(1)
        k_cfg(p, cfg)
        k_acp(p, h1)
        vin.release(1)
        rows_mode(vin, af, aof, cfg, xin, h1, k_gemmr4, k_ldx, k_emitr)
        for _ in range_(cfg[0]):
            for _ in range_(cfg[CFG_ATT]):  # attention: the record, then the cache blocks, then 32 output pieces
                r = af.acquire(2)
                k_ain(r[0], r[1], h1)
                af.release(2)
                for b in range_(cfg[CFG_NOBJ]):
                    kv = af.acquire(2)
                    k_ablk(kv[0], kv[1], h1, xin, qt, b, cfg[CFG_NOBJ])
                    af.release(2)
                for i in range_(4 * NQH + HD // ROWS):
                    o = aof.acquire(1)
                    k_aout(h1, o, i)
                    aof.release(1)
            skip(VIN_A)
        for _ in range_(cfg[1]):
            skip(VIN_B)
        for _ in range_(cfg[6]):
            skip(VIN_C)

    vin = ObjectFifo(piece_ty, depth=3, name="vin")
    workers, wsrc, osink, asrc, asink = [], [], [], [], []
    for col in range(COLS):
        gc = GC[col]
        col_ty = np.ndarray[(CHUNKB * gc,), np.dtype[np.uint8]]
        colo_ty = np.ndarray[(ROWS * gc,), np.dtype[f32]]
        s = ObjectFifo(col_ty, depth=2, name=f"w{col}")
        cw = [ObjectFifo(c_ty, depth=2, name=f"w{col}_{i}") for i in range(gc)]
        ObjectFifoLink(s.cons(), [f.prod() for f in cw], dst_offsets=[i * CHUNKB for i in range(gc)])
        co = [ObjectFifo(o_ty, depth=2, name=f"o{col}_{i}") for i in range(gc)]
        sink = ObjectFifo(colo_ty, depth=2, name=f"o{col}")
        ObjectFifoLink([f.cons() for f in co], sink.prod(), src_offsets=[i * ROWS for i in range(gc)])
        m = mul(col)
        for i in range(gc):
            c = col * CORES + i
            bufs = [Buffer(st_ty, name=f"st{c}"), Buffer(cfg_ty, name=f"cfg{c}"), Buffer(xin_ty, name=f"xin{c}"),
                    Buffer(h_ty, name=f"h{c}"), Buffer(o_ty, name=f"gate{c}")]
            # 4 vin buffers: with 2 (what one-piece acquires get by default) choosing one is so cheap that LLVM
            # unrolls every piece loop of the core program (+2.7 KB of a 16 KB program)
            workers.append(Worker(core_fn, fn_args=[vin.cons(depth=4), cw[i].cons(), co[i].prod(), *bufs, *kerns,
                                                    col * CORES + i * m, m],
                                  tile=Tile(col, 2 + i), stack_size=0x600))
        wsrc.append(s)
        osink.append(sink)
    for j, (col, i) in enumerate(ATT):
        c = col * CORES + i
        af = ObjectFifo(c4_ty, depth=2, name=f"a{j}")
        aof = ObjectFifo(o_ty, depth=2, name=f"ao{j}")
        bufs = [Buffer(cfg_ty, name=f"cfg{c}"), Buffer(xin_ty, name=f"xin{c}"), Buffer(h_ty, name=f"h{c}"),
                Buffer(qt_ty, name=f"qt{c}")]
        # 4 buffers (by default 3, one more than an acquire): the next k, v pair streams in during a block
        workers.append(Worker(att_fn, fn_args=[vin.cons(), af.cons(depth=4), aof.prod(), *bufs, *akerns],
                              tile=Tile(col, 2 + i), stack_size=0x1000))
        asrc.append(af)
        asink.append(aof)

    if rows:
        n, k = SHAPES[rows]
        G, NK = n // (NCORE * ROWS), k // KC
        col_bytes = [G * NK * GC[col] * CHUNKB for col in range(COLS)]
        att_bytes = G * NK * CODEB
    else:
        col_bytes = [chunks_per_col(do_a, g_last) * CHUNKB] * COLS
        att_bytes = 0
    col_off = [sum(col_bytes[:c]) for c in range(COLS)]
    w_total = sum(col_bytes) + NATT * att_bytes
    arena_ty = np.ndarray[(2 * BLOCKW,), np.dtype[f32]]
    w_ty = np.ndarray[(w_total,), np.dtype[np.uint8]]
    cache_ty = np.ndarray[(CACHE,), np.dtype[f32]]
    tok_ty = np.ndarray[(TOKW,), np.dtype[f32]]

    def seq(ar, wb, kvc, tk, vp, *h):
        wp, oc = h[:COLS], h[COLS:2 * COLS]
        ap, ao = h[2 * COLS:2 * COLS + NATT], h[2 * COLS + NATT:]

        def fill(group, off, n, triple=False):
            if triple:
                vp.fill(ar, group=group, offset=off, sizes=[1, 2 * n, 2, PIECE // 2],
                        strides=[0, PIECE // 2, 2 * HID, 1], transfer_len=2 * n * PIECE)
            else:
                vp.fill(ar, group=group, offset=off, sizes=[1, 1, 1, n * PIECE], strides=[0, 0, 0, 1],
                        transfer_len=n * PIECE)

        def drain(group, off, n, col_off=None):
            """a vector of n rows from the GEMV cores: column c holds rows [c n/8, (c+1) n/8), split by its cores
            (written at off + col_off[c], by default contiguous)"""
            for col in range(COLS):
                rpc = n // COLS // GC[col]
                oc[col].drain(ar, wait=True, group=group,
                              offset=off + (col * (n // COLS) if col_off is None else col_off[col]),
                              sizes=[1, rpc // ROWS, GC[col], ROWS], strides=[0, ROWS, rpc, 1],
                              transfer_len=n // COLS)

        gw = TaskGroup()
        for col in range(COLS):
            wp[col].fill(wb, group=gw, offset=col_off[col], sizes=[1, 1, 1, col_bytes[col]], strides=[0, 0, 0, 1],
                         transfer_len=col_bytes[col])
        g = TaskGroup()
        if rows:
            fill(g, A_CFG, 1)
        else:  # the kind's config piece from the per-token buffer
            vp.fill(tk, group=g, offset=tokk * PIECE, sizes=[1, 1, 1, PIECE], strides=[0, 0, 0, 1],
                    transfer_len=PIECE)
        if rows:  # outputs [core][g][token][16 rows] for the 32-way split
            base = sum(col_bytes)
            for j in range(NATT):
                ap[j].fill(wb, group=gw, offset=base + j * att_bytes, sizes=[1, 1, 1, att_bytes],
                           strides=[0, 0, 0, 1], transfer_len=att_bytes)
            fill(g, A_X, NK * 4)
            per = G * ROWS * NT
            for col in range(COLS):
                oc[col].drain(ar, wait=True, group=g, offset=A_Y + col * CORES * per,
                              sizes=[1, G * NT, GC[col], ROWS], strides=[0, ROWS, per, 1],
                              transfer_len=G * NT * GC[col] * ROWS)
            for j, (col, i) in enumerate(ATT):
                ao[j].drain(ar, wait=True, group=g, offset=A_Y + rows_core(col, i) * per,
                            sizes=[1, 1, 1, per], strides=[0, 0, 0, 1], transfer_len=per)
            g.finish()
            gw.finish()
            return
        if do_a and att:  # attention cores: record and cache blocks in; attention output and this k/v out
            for j in range(NATT):
                ap[j].fill(ar, group=g, offset=A_QKV + j * BJ, sizes=[1, 1, 1, 2 * CODEB // 4], strides=[0, 0, 0, 1],
                           transfer_len=2 * CODEB // 4)
                ap[j].fill(kvc, group=g, offset=(j * NB + kv_lo) * KVB, sizes=[1, 1, 1, kv_nobj * KVB],
                           strides=[0, 0, 0, 1], transfer_len=kv_nobj * KVB)
                ao[j].drain(ar, wait=True, group=g, offset=A_ATT + j * NQH * HD // 2, sizes=[1, 1, 1, NQH * HD // 2],
                            strides=[0, 0, 0, 1], transfer_len=NQH * HD // 2)
                kb = (j * NB + kv_blk) * KVB  # this position's k: a dim pair every KB words; v: a row
                ao[j].drain(kvc, wait=True, group=g, offset=kb + kv_cur, sizes=[1, 1, HD // 2, 1],
                            strides=[0, 0, KB, 1], transfer_len=HD // 2)
                ao[j].drain(kvc, wait=True, group=g, offset=kb + KVB // 2 + kv_cur * HD // 2,
                            sizes=[1, 1, 1, HD // 2], strides=[0, 0, 0, 1], transfer_len=HD // 2)
            g.finish()
            g = TaskGroup()
        if do_a:
            fill(g, A_ATT, ATTN // 2 // PIECE)
            drain(g, A_O, HID)
            g.finish()
            g = TaskGroup()
            fill(g, A_O, HID // PIECE)
            fill(g, A_O, HID // PIECE, triple=True)
            fill(g, A_GPRE, HID // PIECE)
            drain(g, A_H1, HID)
            drain(g, A_ACT, INTER)
            g.finish()
            g = TaskGroup()
            fill(g, A_ACT, INTER // PIECE)
            drain(g, A_D, HID)
            g.finish()
            g = TaskGroup()
            fill(g, A_D, HID // PIECE)
            fill(g, A_D, HID // PIECE, triple=True)
        else:
            fill(g, A_H, HID // PIECE)
        fill(g, A_GNEXT, HID // PIECE)
        drain(g, BLOCKW + A_H, HID)  # the next launch's inputs, into the next block
        if g_last * NCORE * ROWS == QKV:  # q/k/v regrouped per KV head (qkv_order: two columns a head)
            drain(g, BLOCKW + A_QKV, QKV, [(c // 2) * BJ + (c % 2) * (QKV // COLS) for c in range(COLS)])
        else:
            drain(g, BLOCKW + A_LAST, g_last * NCORE * ROWS)
        g.finish()
        gw.finish()

    rt = Runtime(seq, [arena_ty, w_ty, cache_ty, tok_ty, vin.prod(), *[f.prod() for f in wsrc],
                       *[f.cons() for f in osink], *[f.prod() for f in asrc], *[f.cons() for f in asink]])
    return Program(iron.get_current_device(), rt, workers=workers).resolve_program()


CFG_M, CFG_NOBJ, CFG_ATT, CFGN = 8, 18, 19, 20


def cfg_words(kind):
    """the config piece's first CFGN words for a launch kind (the core program's dynamic loop counts):
    [doA, !doA, -, rows, G, NK, chain, -], per GEMV-core multiplier (1, 2) [G_O, G_GU/2, G_D, emit, G_last], then
    [cache blocks (set per token), attention on the NPU]"""
    if kind.startswith("rows_"):
        n, k = SHAPES[kind[5:]]
        return (0, 0, 0, 1, n // (NCORE * ROWS), k // KC, 0, 0) + (0,) * 12
    do_a, g_last, att = KINDS[kind]
    per = lambda m: (G_O * m, G_GU // 2 * m, G_D * m, SLICE // ROWS * m, g_last * m)
    return (do_a, 1 - do_a, g_last, 0, 0, 0, 1, 0) + per(1) + per(2) + (KVP0[1], att)


def _spec(kind):
    if kind.startswith("rows_"):
        return dict(do_a=0, g_last=0, rows=kind[5:])
    d, g, att = KINDS[kind]
    return dict(do_a=d, g_last=g, att=att, tokk=TOKK[kind])


def build(bdir, kinds=None):
    """one xclbin (every kind has the same core programs) and an instruction stream per kind; for the PATCHED kinds,
    patch.npz: the instruction words that encode the cache parameters (KVP0), linear in each"""
    for kind in kinds or list(KINDS) + [f"rows_{s}" for s in SHAPES]:
        out = Path(bdir) / kind
        out.mkdir(parents=True, exist_ok=True)
        chain.specialize(**_spec(kind)).compile(xclbin_path=out / "final.xclbin", inst_path=out / "insts.bin")
        if kind in PATCHED:
            derive_patch(out, kind)


def derive_patch(out, kind):
    base = np.fromfile(out / "insts.bin", np.uint32).astype(np.int64)

    def variant(kvp, name):
        d = out / name
        d.mkdir(exist_ok=True)
        kw = dict(_spec(kind), kv_lo=kvp[0], kv_nobj=kvp[1], kv_blk=kvp[2], kv_cur=kvp[3])
        chain.specialize(**kw).compile(xclbin_path=d / "final.xclbin", inst_path=d / "insts.bin")
        w = np.fromfile(d / "insts.bin", np.uint32).astype(np.int64)
        assert w.size == base.size, f"{kind}: instruction stream length changes with {kvp}"
        return w

    coef = []
    for k in range(len(KVP0)):
        kvp = tuple(a + (k == i) for i, a in enumerate(KVP0))
        coef.append(variant(kvp, f"v{k}") - base)
    coef = np.stack(coef)
    idx = np.nonzero(coef.any(axis=0))[0]
    test = (KVP0[0] + 37, KVP0[1] + 11, KVP0[2] + 101, KVP0[3] + 9)  # a combined change must be predicted exactly
    w = variant(test, "vt")
    pred = base[idx] + (np.array(test) - np.array(KVP0)) @ coef[:, idx]
    assert np.array_equal(w[idx], pred) and np.array_equal(np.delete(w, idx), np.delete(base, idx)), \
        f"{kind}: instruction words not linear in the cache parameters"
    np.savez(out / "patch.npz", idx=idx, base=base[idx], coef=coef[:, idx], kvp0=np.array(KVP0))


def patch_insts(words, p, kvp):
    """the instruction stream words (uint32 array, in place) for cache parameters kvp; p: patch.npz contents"""
    words[p["idx"]] = (p["base"] + (np.array(kvp) - p["kvp0"]) @ p["coef"]).astype(np.uint32)


def kv_params(pos, window=None):
    """(first cache block, blocks, pos's block, its slot) and the header (t0, t1) of a decode step at pos: positions
    lo .. pos stream in as whole blocks from lo // KB, pos's own block last (the core puts pos's k/v in slot t1);
    slots t0 .. t1 of those are valid"""
    lo = 0 if window is None else max(0, pos - window + 1)
    lo16 = lo // KB
    nobj = pos // KB - lo16 + 1
    return (lo16, nobj, pos // KB, pos % KB), (lo - lo16 * KB, pos - lo16 * KB)


def qkv_order():
    """q/k/v rows regrouped per KV head j: the 6 query heads 6j..6j+5, k head j, v head j"""
    rows = []
    for j in range(NKV):
        rows += list(range(j * NQH * HD, (j + 1) * NQH * HD))
        rows += list(range(ATTN + j * HD, ATTN + (j + 1) * HD))
        rows += list(range(ATTN + NKV * HD + j * HD, ATTN + NKV * HD + (j + 1) * HD))
    return np.array(rows)


# ---- host-side packing ----

def pack_matrix(q, s, order=None):
    """int4 codes q [n, k] and row scales s [n] -> per column (a list), its rows [c n/8, (c+1) n/8) split by its GEMV
    cores: [g][kc][core][16 rows x 256 B + 16 fp32 scales].  `order` permutes rows first (row j of the packed matrix
    = row order[j] of q)."""
    if order is not None:
        q, s = q[order], s[order]
    n, k = q.shape
    NK, rows = k // KC, n // COLS
    u = (q.astype(np.int16) + 8).astype(np.uint8)
    b = (u[:, 0::2] | (u[:, 1::2] << 4)).astype(np.uint8).reshape(n, NK, KC // 2)
    sc = np.ascontiguousarray(s.astype(np.float32)).view(np.uint8).reshape(n, 4)
    out = []
    for col in range(COLS):
        gc = GC[col]
        G = rows // gc // ROWS
        bc = b[col * rows:(col + 1) * rows].reshape(gc, G, ROWS, NK, KC // 2).transpose(1, 3, 0, 2, 4)
        bc = bc.reshape(G, NK, gc, CODEB)
        scc = sc[col * rows:(col + 1) * rows].reshape(gc, G, ROWS * 4).transpose(1, 0, 2)
        scc = np.broadcast_to(scc[:, None], (G, NK, gc, ROWS * 4))
        out.append(np.concatenate([bc, scc], axis=-1).reshape(-1))
    return out


def gu_order():
    """Packed gate_up row order: per column and GEMV core, pair p -> 16 gate rows (the core's SwiGLU outputs) then
    the same 16 up rows (+INTER)"""
    rows, per_col = [], INTER // COLS
    for col in range(COLS):
        rpc = per_col // GC[col]
        for i in range(GC[col]):
            for p in range(rpc // ROWS):
                base = col * per_col + i * rpc + p * ROWS
                rows += list(range(base, base + ROWS)) + list(range(INTER + base, INTER + base + ROWS))
    return np.array(rows)


def pack_launch(mats):
    """mats: pack_matrix lists in consumption order -> flat bytes, each column's contiguous"""
    return np.concatenate([np.concatenate([m[col] for m in mats]) for col in range(COLS)])


def pack_rows(q):
    """int4 codes [n, k] -> the multi-row kernel's chunks ([k2 256][16 rows][2 k] nibbles) for the 32-way split: per
    column [kc][g][GEMV core] (each padded to CHUNKB, the GEMV FIFOs' object size), then per attention core [kc][g]"""
    n, k = q.shape
    G, NK = n // (NCORE * ROWS), k // KC
    u = (q.astype(np.int16) + 8).astype(np.uint8)
    u = u.reshape(COLS, CORES, G, ROWS, NK, KC // 2, 2).transpose(0, 1, 4, 2, 5, 3, 6)  # [col][core][kc][g][k2][r][2]
    nib = lambda x: (x.reshape(-1)[0::2] | (x.reshape(-1)[1::2] << 4)).astype(np.uint8).reshape(-1, CODEB)
    pad = lambda b: np.concatenate([b, np.zeros((b.shape[0], CHUNKB - CODEB), np.uint8)], axis=1).reshape(-1)
    link = [pad(nib(u[col, :GC[col]].transpose(1, 2, 0, 3, 4, 5))) for col in range(COLS)]
    return np.concatenate(link + [nib(u[col, i]).reshape(-1) for col, i in ATT])  # the attention cores': unpadded
