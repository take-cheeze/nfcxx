#!/usr/bin/env python3
"""Fused PLaMo 3 decode chain on XDNA2: one launch runs a layer's o -> norm/residual -> gate_up -> SwiGLU -> down
-> norm/residual -> the next layer's input norm -> its qkv (or the final norm and the LM head).  The host only does
attention between launches.

32 cores (8 columns x 4) split every matrix by rows: core c owns rows [c*G*16, (c+1)*G*16).  Each column streams its
cores' weight chunks (16 rows x 512 int4 + 16 fp32 row scales = 4160 B) shim -> memtile -> split.  Vectors go through
an fp32 arena in DDR: cores emit their row slices (16 floats an object, joined per column), the runtime sequence
drains them, then broadcasts whole vectors back (512-float pieces), and every core does the norms redundantly.

Launch kinds (one xclbin; the core program reads cfg = [doA, !doA, G_last, rows, G, NK, chain] from the first piece):
  first: h (embedding) -> pre_mixer norm -> qkv          (doA = 0, G_last = 8)
  mid:   attention output -> o ... -> next layer's qkv  (doA = 1, G_last = 8)
  last:  attention output -> o ... -> final norm -> head (doA = 1, G_last = 210)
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
# multi-row mode: x slices (up to 20 K slices of 2048 floats) and the outputs [n/16][8 tokens][16 rows]
NT = 8
A_X = A_LAST + 107520
A_Y = A_X + (INTER // KC) * KC * NT // 2
ARENA = A_Y + 2 * INTER * NT
# multi-row shapes (rows, k): the LM head in 6 launches
VOCAB, HEAD_PARTS = 107520, 6
SHAPES = {"qkv": (QKV, HID), "o": (HID, ATTN), "gu": (2 * INTER, HID), "d": (HID, INTER),
          "head": (VOCAB // HEAD_PARTS, HID)}

# Core roles: columns 0-5 run 4 GEMV cores; columns 6 and 7 run 2 (rows 2-3; twice the rows each, the GEMV inner loop
# is ~4x faster than a core's share of the stream) and 2 attention cores (rows 4-5, one per KV head, a program of their
# own).  A matrix splits evenly by column (n/8 rows each), then by the column's GEMV cores; the multi-row mode keeps
# all 32 cores (the attention cores fed through channels of their own: that kernel has no headroom).
GC = [4, 4, 4, 4, 4, 4, 2, 2]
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


@iron.jit
def chain(arena: In, wts: In, *, do_a: CompileTime[int], g_last: CompileTime[int], rows: CompileTime[str] = ""):
    f32 = np.float32
    piece_ty = np.ndarray[(PIECE,), np.dtype[f32]]
    c_ty = np.ndarray[(CHUNKB,), np.dtype[np.uint8]]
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
    k_res = K("RES", [piece_ty, piece_ty, piece_ty, h_ty, st_ty, i32])
    k_nx = K("NX", [piece_ty, h_ty, xin_ty, st_ty, i32])
    k_emit = K("EMIT", [h_ty, o_ty, i32, i32])
    k_gemmr = K("GEMMR", [c_ty, h_ty, xin_ty, i32, i32])
    k_ldx = K("LDX", [piece_ty, h_ty, i32])
    k_emitr = K("EMITR", [xin_ty, o_ty, i32, i32])
    kerns = [k_gemv, k_silu, k_cfg, k_ldbf, k_ldf, k_ss, k_res, k_nx, k_emit, k_gemmr, k_ldx, k_emitr]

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
            for i in range_(n):
                t = vin.acquire(3)
                k_res(t[0], t[1], t[2], h1, st, i)
                vin.release(3)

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
    VIN_A = ATTN // 2 // PIECE + 2 * (HID // PIECE + 3 * HID // PIECE) + HID // PIECE + INTER // PIECE
    VIN_B, VIN_C = HID // PIECE, HID // PIECE

    def att_fn(vin, af, aof, cfg, xin, h1, k_cfg, k_gemmr, k_ldx, k_emitr):
        def skip(n):
            for _ in range_(n):
                vin.acquire(1)
                vin.release(1)

        p = vin.acquire(1)
        k_cfg(p, cfg)
        vin.release(1)
        rows_mode(vin, af, aof, cfg, xin, h1, k_gemmr, k_ldx, k_emitr)
        for _ in range_(cfg[0]):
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
            workers.append(Worker(core_fn, fn_args=[vin.cons(), cw[i].cons(), co[i].prod(), *bufs, *kerns,
                                                    col * CORES + i * m, m],
                                  tile=Tile(col, 2 + i), stack_size=0x600))
        wsrc.append(s)
        osink.append(sink)
    for j, (col, i) in enumerate(ATT):
        c = col * CORES + i
        af = ObjectFifo(c_ty, depth=2, name=f"a{j}")
        aof = ObjectFifo(o_ty, depth=2, name=f"ao{j}")
        bufs = [Buffer(cfg_ty, name=f"cfg{c}"), Buffer(xin_ty, name=f"xin{c}"), Buffer(h_ty, name=f"h{c}")]
        workers.append(Worker(att_fn, fn_args=[vin.cons(), af.cons(), aof.prod(), *bufs, k_cfg, k_gemmr, k_ldx,
                                               k_emitr], tile=Tile(col, 2 + i), stack_size=0x600))
        asrc.append(af)
        asink.append(aof)

    if rows:
        n, k = SHAPES[rows]
        G, NK = n // (NCORE * ROWS), k // KC
        col_bytes = [G * NK * GC[col] * CHUNKB for col in range(COLS)]
        att_bytes = G * NK * CHUNKB
    else:
        col_bytes = [chunks_per_col(do_a, g_last) * CHUNKB] * COLS
        att_bytes = 0
    col_off = [sum(col_bytes[:c]) for c in range(COLS)]
    w_total = sum(col_bytes) + NATT * att_bytes
    arena_ty = np.ndarray[(ARENA,), np.dtype[f32]]
    w_ty = np.ndarray[(w_total,), np.dtype[np.uint8]]

    def seq(ar, wb, vp, *h):
        wp, oc = h[:COLS], h[COLS:2 * COLS]
        ap, ao = h[2 * COLS:2 * COLS + NATT], h[2 * COLS + NATT:]

        def fill(group, off, n, triple=False):
            if triple:
                vp.fill(ar, group=group, offset=off, sizes=[1, n, 3, PIECE], strides=[0, PIECE, HID, 1],
                        transfer_len=3 * n * PIECE)
            else:
                vp.fill(ar, group=group, offset=off, sizes=[1, 1, 1, n * PIECE], strides=[0, 0, 0, 1],
                        transfer_len=n * PIECE)

        def drain(group, off, n):
            """a vector of n rows from the GEMV cores: column c holds rows [c n/8, (c+1) n/8), split by its cores"""
            for col in range(COLS):
                rpc = n // COLS // GC[col]
                oc[col].drain(ar, wait=True, group=group, offset=off + col * (n // COLS),
                              sizes=[1, rpc // ROWS, GC[col], ROWS], strides=[0, ROWS, rpc, 1],
                              transfer_len=n // COLS)

        gw = TaskGroup()
        for col in range(COLS):
            wp[col].fill(wb, group=gw, offset=col_off[col], sizes=[1, 1, 1, col_bytes[col]], strides=[0, 0, 0, 1],
                         transfer_len=col_bytes[col])
        g = TaskGroup()
        fill(g, A_CFG, 1)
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
        drain(g, A_H2, HID)
        drain(g, A_LAST, g_last * NCORE * ROWS)
        g.finish()
        gw.finish()

    rt = Runtime(seq, [arena_ty, w_ty, vin.prod(), *[f.prod() for f in wsrc], *[f.cons() for f in osink],
                       *[f.prod() for f in asrc], *[f.cons() for f in asink]])
    return Program(iron.get_current_device(), rt, workers=workers).resolve_program()


KINDS = {"first": (0, 8), "mid": (1, 8), "last": (1, 210)}


CFG_M, CFGN = 8, 18


def cfg_words(kind):
    """the config piece's first CFGN words for a launch kind (the core program's dynamic loop counts):
    [doA, !doA, -, rows, G, NK, chain, -] then per GEMV-core multiplier (1, 2): [G_O, G_GU/2, G_D, emit, G_last]"""
    if kind.startswith("rows_"):
        n, k = SHAPES[kind[5:]]
        return (0, 0, 0, 1, n // (NCORE * ROWS), k // KC, 0, 0) + (0,) * 10
    do_a, g_last = KINDS[kind]
    per = lambda m: (G_O * m, G_GU // 2 * m, G_D * m, SLICE // ROWS * m, g_last * m)
    return (do_a, 1 - do_a, g_last, 0, 0, 0, 1, 0) + per(1) + per(2)


def build(bdir):
    """one xclbin (mid's; every kind has the same core program) and an instruction stream per kind"""
    specs = {k: dict(do_a=d, g_last=g) for k, (d, g) in KINDS.items()}
    specs.update({f"rows_{s}": dict(do_a=0, g_last=0, rows=s) for s in SHAPES})
    for kind, kw in specs.items():
        out = Path(bdir) / kind
        out.mkdir(parents=True, exist_ok=True)
        chain.specialize(**kw).compile(xclbin_path=out / "final.xclbin", inst_path=out / "insts.bin")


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
    """int4 codes [n, k] -> the multi-row kernel's chunks ([k2 256][16 rows][2 k] nibbles, each padded to CHUNKB, the
    FIFO's object size) for the 32-way split: per column [kc][g][GEMV core], then per attention core [kc][g]"""
    n, k = q.shape
    G, NK = n // (NCORE * ROWS), k // KC
    u = (q.astype(np.int16) + 8).astype(np.uint8)
    u = u.reshape(COLS, CORES, G, ROWS, NK, KC // 2, 2).transpose(0, 1, 4, 2, 5, 3, 6)  # [col][core][kc][g][k2][r][2]
    nib = lambda x: (x.reshape(-1)[0::2] | (x.reshape(-1)[1::2] << 4)).astype(np.uint8).reshape(-1, CODEB)
    parts = [np.ascontiguousarray(u[col, :GC[col]].transpose(1, 2, 0, 3, 4, 5)) for col in range(COLS)]
    parts += [u[col, i] for col, i in ATT]
    b = np.concatenate([nib(x) for x in parts])
    return np.concatenate([b, np.zeros((b.shape[0], CHUNKB - CODEB), np.uint8)], axis=1).reshape(-1)
