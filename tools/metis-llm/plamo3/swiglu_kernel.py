#!/usr/bin/env python3
"""The gate/up projection with SwiGLU on the card, for one AI core's share of the MLP's intermediate columns.

act = silu(x @ Wg * sg) * (x @ Wu * su) for x [M, K] (hi/lo int8 rows and a per-row scale sx, as metis_gemm's
split programs take them) and the core's I columns of gate and up (int8, per-column scales sg / su):
- per 64-column gate block, then per up block: the IMC dot of the hi and lo rows, combined and times the row scale
  sx[m] (IFD 1) on the DPU, into L1 (g and u of a column block side by side, float32);
- one elementwise datapath: (g, u) pairs through IFD 0 and their column scales through IFD 1, silu(g) by the SDK's
  chained piecewise-linear SiLU table (`llm.luts.generate_lut_table`), times u: act, fp16 [M, I] (half the output
  of returning gate and up).
With Nd (`card_build.py --mlp`) the whole MLP: act (its fixed scale folded into su) is quantized on the DPU into
PARTS int8 rows in L1 and multiplied by the core's rows of down; the output is the core's partial down product.
The per-layer column scales sit in the constant pool after the weights (`SC_MARK` locates them in a compiled
placeholder; `core_blob` patches weights and scales into a copy of that pool for each graph).

    python swiglu_kernel.py [--rows 64] [--Nd 2560]   # build for random weights, run on the card, check
    python swiglu_kernel.py --Nd 2560 --dbg q         # debug outputs: u, g, silu, a (act), q (the int8 parts)
"""

import argparse
import os
import re
import sys
import tempfile
import time
from pathlib import Path

import numpy as np

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from metis_gemm import OUT_SCALE, SPLIT_LO, band_datapath, banded, blocked  # noqa: E402

SILU_RANGE = (-6.0, 6.0)


def silu_table(n_luts):
    sys.path.insert(0, os.path.expanduser("~/voyager-sdk/model_axscript"))
    from llm.luts import generate_lut_table

    return generate_lut_table("silu", *SILU_RANGE, n_luts).astype(np.float32)


ROUND = 1536.0  # 1.5 * 2^10: v + ROUND - ROUND is v rounded to an integer in the DPU's float18 (10-bit mantissa)
# DPU constants of the quantize and down datapaths, as pwords in the scales' buffer (literal constants there were
# staged by the compiler at L1 offset 0, over g/u still in use: some lanes of row 0 came out inf)
KC = (ROUND, SPLIT_LO, 1.0 / SPLIT_LO, SPLIT_LO**-2, OUT_SCALE)
PARTS = 3  # int8 parts of the on-card quantized act (v = p0 + p1 / SPLIT_LO + p2 / SPLIT_LO^2)


def gu_order(Wg, Wu, chunks=1):
    """gate / up's columns in the order the kernel computes their blocks: per chunk, its gate then its up columns."""
    Ic = Wg.shape[1] // chunks
    return np.concatenate([w[:, c * Ic:(c + 1) * Ic] for c in range(chunks) for w in (Wg, Wu)], 1)


def layout(W, band):
    return banded(W, 2) if band else blocked(W, 1)


def source(K, I, M, n_luts=2, dbg=None, Nd=0, sx_pad=1, chunks=1, band=False):
    """dbg: output an intermediate instead: u, g, silu; with Nd: a (act in L1), qa (act after the quantize pass),
    q (the int8 parts).
    Nd > 0: the down projection follows on the card. act (its scale folded into up's column scales) is split into
    PARTS int8 rows in L1 and multiplied by the core's I rows of down (Nd columns): the output is the core's
    partial down product, fp16 [M, Nd] times OUT_SCALE (the host sums the cores' partials).
    chunks: gate/up, SwiGLU and the quantization run over that many chunks of the I columns in turn (their float32
    g / u and act in L1 a chunk at a time: L1 room for more rows); down then takes all of q.
    band (chunks of 2 columns): 2 column blocks an IMC load, a row's input streamed once for the two
    (`metis_gemm.source_band`): a load is a chunk's gate pair, its up pair or a pair of down's columns. Two and not
    four: the slots take no more L1 than before, and up to 256 rows a pair's rows (26 us, down 38) already take
    less than its weights' way from DDR (~56 us with 4 cores). (Loading 4 columns in two parts does not work: alto
    programs the whole IMC buffer each time, the part not loaded with zeros.)"""
    KB, NB, NBd = K // 64, I // 64, Nd // 64
    CH = chunks
    NBc = NB // CH
    assert NB % CH == 0 and NBc % 2 == 0 and (CH == 1 or (Nd and not dbg)), (NB, CH, dbg)
    GU = "float32x64"  # g, u in L1 (fp16 here came out inf, with or without the slot axis last)
    assert not Nd or I <= 64 * 64, I  # down's K part (the core's I) in one IMC load
    assert KB <= 64, K  # one IMC load a column block
    assert not band or (NBc == 2 and NBd % 4 == 0 and Nd and not dbg), (NBc, NBd, dbg)
    L = []
    w = L.append
    w("@A.ir_module\nclass SwiGLU:\n    @A.prim_func")
    w(f'    def main(x: A.Buffer(({2 * M}, {KB}), "int8x64", scope=A.DDR), '
      f'sx: A.Buffer(({M}, {sx_pad}), "float32x64", scope=A.DDR)):')  # a row's scale: word 0 of sx_pad
    i = "        "
    if dbg in ("a", "qa"):
        w(f'{i}o = A.alloc_buffer(({M * NB},), "float16x64", scope=A.DDR)')
    elif dbg == "q":
        w(f'{i}o = A.alloc_buffer(({M * NB * PARTS},), "int8x64", scope=A.DDR)')
    elif band:
        w(f'{i}o = A.alloc_buffer(({M}, {NBd // 4}, 2, 2), "float16x64", scope=A.DDR)')
    elif Nd:  # the two weight slots' blocks side by side (a trailing axis of 2), same bytes as [M, Nd]
        w(f'{i}o = A.alloc_buffer(({M}, {NBd // 2}, 2), "float16x64", scope=A.DDR)')
    else:
        w(f'{i}o = A.alloc_buffer(({M}, {NB}), "float16x64", scope=A.DDR)')
    w(f'{i}wt = A.alloc_constant(WVAL, dtype="int8x64", scope=A.DDR)')
    w(f'{i}sc = A.alloc_constant(SCVAL, dtype="float32x64", scope=A.DDR)')
    w(f'{i}s = A.alloc_buffer(({2 * M}, {KB}), "int8x64", scope=A.L1)')
    w(f"{i}axol.atomic.copy(x, output=s)")
    w(f'{i}sxl = A.alloc_buffer(({M}, 1), "float32x64", scope=A.L1)')
    w(f"{i}axol.atomic.copy(sx[:, 0:1], output=sxl)")
    # the SiLU LUT rows, the DPU constants KC, then sg, su of each column block: one buffer, IFD 1's stream
    C0 = n_luts + len(KC)
    w(f'{i}scl = A.alloc_buffer(({C0 + 2 * NB},), "float32x64", scope=A.L1)')
    w(f"{i}axol.atomic.copy(sc, output=scl)")
    # g, u of (m, j) adjacent; j = 2 j2 + slot (the weight slot that computed it: a trailing axis of 2)
    w(f'{i}gu_l1 = A.alloc_buffer(({M}, 2, 2), "{GU}", scope=A.L1)' if band else  # [m, gate / up, j]
      f'{i}gu_l1 = A.alloc_buffer(({M}, 2, {NBc // 2}, 2), "{GU}", scope=A.L1)')  # [m, gate / up, j2, slot]
    w(f'{i}o_l1 = A.alloc_buffer(({M}, {NBd // 4}, 2, 2), "float16x64", scope=A.L1)' if band else
      f'{i}o_l1 = A.alloc_buffer(({M}, {NBd // 2}, 2), "float16x64", scope=A.L1)' if Nd else
      f'{i}o_l1 = A.alloc_buffer(({M}, {NB}), "float16x64", scope=A.L1)')
    if Nd:
        w(f'{i}a_l1 = A.alloc_buffer(({M * NBc},), "float16x64", scope=A.L1)')
        # the parts flat, in the order the DPU pushes them (row, column block, part): a strided ODR pattern
        # ([PARTS m + p, j]) came out wrong in some lanes
        w(f'{i}q_l1 = A.alloc_buffer(({M * NB * PARTS},), "int8x64", scope=A.L1)')
    assert NB % 2 == 0 and NBd % 2 == 0, (NB, NBd)
    # the weights through two L1 slots: the next block's copy (channel 1) runs while this block computes (the
    # SDK's weight pipeline; Omega: the copy goes out after this block's IMC load)
    wb = 2 if band else 1  # column blocks a slot
    w(f'{i}w_l1a = A.alloc_buffer(({K}, {wb}), "int8x64", scope=A.L1)')
    w(f'{i}w_l1b = A.alloc_buffer(({K}, {wb}), "int8x64", scope=A.L1)')
    w(f"{i}w_imc = A.alloc_imc(({KB}, {wb}))")
    if Nd:  # down's own slots: two loop nests writing one buffer fail alto's tiling ("Variable mismatch")
        w(f'{i}wd_l1a = A.alloc_buffer(({I}, {wb}), "int8x64", scope=A.L1)')
        w(f'{i}wd_l1b = A.alloc_buffer(({I}, {wb}), "int8x64", scope=A.L1)')
        w(f"{i}wd_imc = A.alloc_imc(({NB}, {wb}))")

    def load(ind, name, rows, base, nxt, slot):
        """Slot's pair into the IMC, pair `nxt` into the other slot under it and the compute that follows."""
        ops = [f"axol.atomic.load_imc({name}_l1{'ab'[slot]}, imc={name}_imc)",
               f"axol.atomic.copy(wt[{base} + {nxt} * {rows}:{base} + {nxt} * {rows} + {rows}, 0:2], "
               f"output={name}_l1{'ba'[slot]}, id=\"{name}{slot}\", channel=1)"]
        for op in ops:
            w(ind + op)

    if band:
        w(f'{i}axol.atomic.copy(wt[0:{K}, 0:2], output=w_l1a, id="w_first", channel=1)')
        w(f'{i}A.waits("w_first")')
    else:
        w(f'{i}axol.atomic.copy(wt[0:{K}, 0:1], output=w_l1a, id="wl_first", channel=1)')
        w(f'{i}A.waits("wl_first")')
    i0 = i
    ch = "0"
    if CH > 1:  # the chunks: blocks in the order gu_order stores them
        w(f"{i}for ch in A.serial({CH}):")
        i, ch = i + "    ", "ch"
    # phases 0 / 1: the gate / up dot products (hi + lo / SPLIT_LO) of each column block -> gu_l1
    if band:
        for ph in range(2):
            load(i, "w", K, 0, f"A.min(2 * ch + {ph + 1}, {2 * CH - 1})", ph)
            w(f"{i}for m in A.serial({M}):")
            L.extend(band_datapath(i + "    ", KB, 2, 2, "s[2 * m + p, kb]", "w_imc", GU, f"gu_l1[m, {ph}, n]",
                                   "sxl[m, 0]", 1))
            w(f'{i}A.waits("w{ph}")')
    else:
        w(f"{i}for ph, j2 in A.grid(2, {NBc // 2}):")
    for slot in range(0 if band else 2):
        j = i + "    "
        nxt = f"A.min({ch} * {2 * NBc} + ph * {NBc} + 2 * j2 + {slot + 1}, {2 * NB - 1})"
        w(f"{j}axol.atomic.load_imc(w_l1{'ab'[slot]}, imc=w_imc)")
        w(f"{j}axol.atomic.copy(wt[{nxt} * {K}:{nxt} * {K} + {K}, 0:1], output=w_l1{'ba'[slot]}, "
          f'id="wl{slot}", channel=1)')
        w(f"{j}for m in A.serial({M}):")
        d = j + "    "
        w(f"{d}with A.Datapath(kind=A.DP_MVMEXE):")
        e = d + "    "
        w(f'{e}ifd_stream = A.decl_stream("int8x64")')
        w(f'{e}mvm_stream = A.decl_stream("int32x64")')
        w(f'{e}dpu_stream = A.decl_stream("{GU}")')
        w(f'{e}sxs = A.decl_stream("float32x64")')
        w(f"{e}for h in A.serial(2):")
        w(f"{e}    for kb in A.serial({KB}):")
        w(f"{e}        with A.IFD(num=0):")
        w(f"{e}            ifd_stream.push(s[2 * m + h, kb])")
        w(f"{e}for h in A.serial(2):")
        w(f"{e}    with A.pseudo.MatMul():")
        w(f"{e}        acc = A.mvm_accumulator()")
        w(f"{e}        A.reset_accumulator(acc)")
        w(f"{e}        for kb in A.serial({KB}):")
        w(f"{e}            acc += A.mvm_1x1(ifd_stream.pop(), w_imc[kb, 0])")
        w(f"{e}        mvm_stream.push(acc)")
        w(f"{e}with A.IFD(num=1):")  # units in order: IFD 0, MVM, IFD 1, DPU, ODR
        w(f"{e}    sxs.push(sxl[m, 0])")
        w(f"{e}with A.DPU():")
        f = e + "    "
        w(f'{f}a = A.var("float18x64")')
        w(f'{f}b = A.var("float18x64")')
        w(f'{f}a = A.cast(mvm_stream.pop(), "float18x64")')
        w(f'{f}b = A.cast(mvm_stream.pop(), "float18x64")')
        w(f'{f}b = b * A.cast({1.0 / SPLIT_LO}, "float18x64")')
        w(f"{f}a = a + b")
        w(f'{f}b = A.cast(sxs.pop(), "float18x64")')
        w(f"{f}a = a * b")
        w(f'{f}dpu_stream.push(A.cast(a, "{GU}"))')
        w(f"{e}with A.ODR():")
        w(f"{e}    gu_l1[m, ph, j2, {slot}] = dpu_stream.pop()")
        w(f'{j}A.waits("wl{slot}")')
    # phase 2: one elementwise datapath: (g, u) pairs through IFD 0, the pairs of column scales through IFD 1 (one
    # buffer a port), silu by the SDK's chained LUT
    w(f"{i}with A.Datapath():")
    e = i + "    "
    w(f'{e}vs = A.decl_stream("{GU}")')
    w(f'{e}ss = A.decl_stream("float32x64")')
    w(f'{e}os = A.decl_stream("float16x64")')
    if band:
        w(f"{e}for m, sl, t in A.grid({M}, 2, 2):")
    else:
        w(f"{e}for m, j2, sl, t in A.grid({M}, {NBc // 2}, 2, 2):")
    w(f"{e}    with A.IFD(num=0):")
    w(f"{e}        vs.push(gu_l1[m, t, sl])" if band else f"{e}        vs.push(gu_l1[m, t, j2, sl])")
    w(f"{e}for k in A.serial({n_luts}):")
    w(f"{e}    with A.IFD(num=1):")
    w(f"{e}        ss.push(scl[k])")
    w(f"{e}for m, j, t in A.grid({M}, {NBc}, 2):")
    w(f"{e}    with A.IFD(num=1):")
    w(f"{e}        ss.push(scl[{C0} + {ch} * {2 * NBc} + 2 * j + t])")  # (m, j = 2 j2 + sl, t): the order gu_l1 is read in
    w(f"{e}with A.DPU():")
    f = e + "    "
    for r in ("g", "u", "t", "r"):
        w(f'{f}{r} = A.var("float18x64")')
    # the LUT in registers, loaded once (as the SDK's RMSNorm does): read as direct DPU operands, its rows came out
    # wrong in some lanes once the kernel had more datapaths
    w(f'{f}lr = A.array("float18x64", size={n_luts})')
    w(f"{f}with A.init():")
    for k in range(n_luts):
        w(f'{f}    lr[{k}] = A.cast(ss.pop(), "float18x64")')
    w(f"{f}for m in A.serial({M * NBc}):")
    h = f + "    "
    w(f'{h}g = A.cast(vs.pop(), "float18x64")')
    w(f'{h}t = A.cast(ss.pop(), "float18x64")')
    w(f"{h}g = g * t")
    w(f'{h}u = A.cast(vs.pop(), "float18x64")')
    w(f'{h}t = A.cast(ss.pop(), "float18x64")')
    w(f"{h}u = u * t")
    w(f"{h}r = tops.lut(g, lr[0])")
    for k in range(1, n_luts):
        w(f"{h}t = tops.lut(g, lr[{k}])")
        w(f"{h}r = r + t")
    w(f"{h}" + {"g": "r = g", "u": "r = u", "silu": "r = r"}.get(dbg, "r = r * u"))
    if not Nd:
        w(f'{h}os.push(A.cast(r, "float16x64"))')
        w(f"{e}for m, j in A.grid({M}, {NB}):")
        w(f"{e}    with A.ODR():")
        w(f"{e}        o_l1[m, j] = os.pop()")
        w(f"{i}axol.atomic.copy(o_l1, output=o)")
        w(f"{i}A.output(o)")
        return "\n".join(L) + "\n"
    # act (fp16: L1 room; the DPU's float18 has the same 10-bit mantissa) to L1, then a datapath of its own quantizes it (computed in the SwiGLU datapath, the parts came out
    # saturated in some lanes, though each step alone was right)
    w(f'{h}os.push(A.cast(r, "float16x64"))')
    w(f"{e}for m, j in A.grid({M}, {NBc}):")
    w(f"{e}    with A.ODR():")
    w(f"{e}        a_l1[m * {NBc} + j] = os.pop()")
    if dbg == "a":
        w(f"{i}axol.atomic.copy(a_l1, output=o)")
        w(f"{i}A.output(o)")
        return "\n".join(L) + "\n"
    # quantize: PARTS int8 rows, each the rounded remainder of the last times SPLIT_LO (the int8 cast saturates)
    w(f"{i}with A.Datapath():")
    e = i + "    "
    w(f'{e}xs = A.decl_stream("float16x64")')
    w(f'{e}qs = A.decl_stream("int8x64")')
    w(f'{e}ks = A.decl_stream("float32x64")')
    w(f"{e}for n in A.serial({M * NBc}):")
    w(f"{e}    with A.IFD(num=0):")
    w(f"{e}        xs.push(a_l1[n])")
    w(f"{e}for k in A.serial(2):")
    w(f"{e}    with A.IFD(num=1):")
    w(f"{e}        ks.push(scl[{n_luts} + k])")
    w(f"{e}with A.DPU():")
    f = e + "    "
    w(f'{f}v = A.var("float18x64")')
    w(f'{f}t = A.var("float18x64")')
    w(f'{f}kr = A.array("float18x64", size=2)')  # ROUND, SPLIT_LO
    w(f"{f}with A.init():")
    w(f'{f}    kr[0] = A.cast(ks.pop(), "float18x64")')
    w(f'{f}    kr[1] = A.cast(ks.pop(), "float18x64")')
    w(f"{f}for n in A.serial({M * NBc}):")
    h = f + "    "
    w(f'{h}v = A.cast(xs.pop(), "float18x64")')
    for k in range(PARTS):
        if k:
            w(f"{h}v = v - t")
            w(f"{h}v = v * kr[1]")
        if k < PARTS - 1:
            w(f"{h}t = v + kr[0]")
            w(f"{h}t = t - kr[0]")
            w(f'{h}qs.push(A.cast(t, "int8x64"))')
        else:
            w(f'{h}qs.push(A.cast(v, "int8x64"))')
    if CH == 1:
        w(f"{e}for n in A.serial({M * NB * PARTS}):")
        w(f"{e}    with A.ODR():")
        w(f"{e}        q_l1[n] = qs.pop()")
    else:  # the chunk's columns of every row (q row-major over all chunks: down's IFD strides stay under 128)
        w(f"{e}for m, n in A.grid({M}, {NBc * PARTS}):")
        w(f"{e}    with A.ODR():")
        w(f"{e}        q_l1[m * {NB * PARTS} + {ch} * {NBc * PARTS} + n] = qs.pop()")
    i = i0
    if dbg == "qa":  # a_l1 after the quantize pass
        w(f"{i}axol.atomic.copy(a_l1, output=o)")
        w(f"{i}A.output(o)")
        return "\n".join(L) + "\n"
    if dbg == "q":
        w(f"{i}axol.atomic.copy(q_l1, output=o)")
        w(f"{i}A.output(o)")
        return "\n".join(L) + "\n"
    # down: per 64-column block of the output, the core's I rows of down in the IMC, the PARTS rows of each act row
    # (issued before the SwiGLU datapath to overlap it, this copy's wait found no pending start)
    if band:
        base = 2 * CH * K  # rows of wt: gate and up's bands
        w(f'{i}axol.atomic.copy(wt[{base}:{base + I}, 0:2], output=wd_l1a, id="wd_first", channel=1)')
        w(f'{i}A.waits("wd_first")')
        w(f"{i}for j in A.serial({NBd // 4}):")
        j = i + "    "
        for slot in range(2):
            load(j, "wd", I, base, f"A.min(2 * j + {slot + 1}, {NBd // 2 - 1})", slot)
            w(f"{j}for m in A.serial({M}):")
            d = j + "    "
            w(f"{d}with A.Datapath(kind=A.DP_MVMEXE):")
            e = d + "    "
            w(f'{e}ifd_stream = A.decl_stream("int8x64")')
            w(f'{e}mvm_stream = A.decl_stream("int32x64")')
            w(f'{e}dpu_stream = A.decl_stream("float16x64")')
            w(f"{e}for p, n, kb in A.grid({PARTS}, 2, {NB}):")
            w(f"{e}    with A.IFD(num=0):")
            w(f"{e}        ifd_stream.push(q_l1[(m * {NB} + kb) * {PARTS} + p])")
            w(f"{e}for p, n in A.grid({PARTS}, 2):")
            w(f"{e}    with A.pseudo.MatMul():")
            w(f"{e}        acc = A.mvm_accumulator()")
            w(f"{e}        A.reset_accumulator(acc)")
            w(f"{e}        for kb in A.serial({NB}):")
            w(f"{e}            acc += A.mvm_1x1(ifd_stream.pop(), wd_imc[kb, n])")
            w(f"{e}        mvm_stream.push(acc)")
            w(f'{e}ks = A.decl_stream("float32x64")')
            w(f"{e}for k in A.serial(3):")
            w(f"{e}    with A.IFD(num=1):")
            w(f"{e}        ks.push(scl[{n_luts + 2} + k])")
            w(f"{e}with A.DPU():")
            f = e + "    "
            w(f'{f}r = A.array("float18x64", size=2)')
            w(f'{f}b = A.var("float18x64")')
            w(f'{f}c = A.var("float18x64")')
            for n in range(2):
                w(f'{f}r[{n}] = A.cast(mvm_stream.pop(), "float18x64")')
            for k in range(1, PARTS):
                w(f'{f}c = A.cast(ks.pop(), "float18x64")')
                for n in range(2):
                    w(f'{f}b = A.cast(mvm_stream.pop(), "float18x64")')
                    w(f"{f}b = b * c")
                    w(f"{f}r[{n}] = r[{n}] + b")
            w(f'{f}c = A.cast(ks.pop(), "float18x64")')
            for n in range(2):
                w(f"{f}b = r[{n}] * c")
                w(f'{f}dpu_stream.push(A.cast(b, "float16x64"))')
            w(f"{e}for n in A.serial(2):")
            w(f"{e}    with A.ODR():")
            w(f"{e}        o_l1[m, j, {slot}, n] = dpu_stream.pop()")
            w(f'{j}A.waits("wd{slot}")')
        w(f"{i}axol.atomic.copy(o_l1, output=o)")
        w(f"{i}A.output(o)")
        return "\n".join(L) + "\n"
    w(f'{i}axol.atomic.copy(wt[{2 * NB * K}:{2 * NB * K + I}, 0:1], output=wd_l1a, id="wd_first", channel=1)')
    w(f'{i}A.waits("wd_first")')
    w(f"{i}for j2 in A.serial({NBd // 2}):")
    for slot in range(2):
        j = i + "    "
        nxt = f"({2 * NB} + A.min(2 * j2 + {slot + 1}, {NBd - 1}))"
        w(f"{j}axol.atomic.load_imc(wd_l1{'ab'[slot]}, imc=wd_imc)")
        w(f"{j}axol.atomic.copy(wt[{nxt} * {I}:{nxt} * {I} + {I}, 0:1], output=wd_l1{'ba'[slot]}, "
          f'id="wd{slot}", channel=1)')
        w(f"{j}for m in A.serial({M}):")
        d = j + "    "
        w(f"{d}with A.Datapath(kind=A.DP_MVMEXE):")
        e = d + "    "
        w(f'{e}ifd_stream = A.decl_stream("int8x64")')
        w(f'{e}mvm_stream = A.decl_stream("int32x64")')
        w(f'{e}dpu_stream = A.decl_stream("float16x64")')
        w(f"{e}for p in A.serial({PARTS}):")
        w(f"{e}    for kb in A.serial({NB}):")
        w(f"{e}        with A.IFD(num=0):")
        w(f"{e}            ifd_stream.push(q_l1[(m * {NB} + kb) * {PARTS} + p])")
        w(f"{e}for p in A.serial({PARTS}):")
        w(f"{e}    with A.pseudo.MatMul():")
        w(f"{e}        acc = A.mvm_accumulator()")
        w(f"{e}        A.reset_accumulator(acc)")
        w(f"{e}        for kb in A.serial({NB}):")
        w(f"{e}            acc += A.mvm_1x1(ifd_stream.pop(), wd_imc[kb, 0])")
        w(f"{e}        mvm_stream.push(acc)")
        w(f'{e}ks = A.decl_stream("float32x64")')
        w(f"{e}for k in A.serial(3):")  # 1 / SPLIT_LO, 1 / SPLIT_LO^2, OUT_SCALE
        w(f"{e}    with A.IFD(num=1):")
        w(f"{e}        ks.push(scl[{n_luts + 2} + k])")
        w(f"{e}with A.DPU():")
        f = e + "    "
        w(f'{f}a = A.var("float18x64")')
        w(f'{f}b = A.var("float18x64")')
        w(f'{f}c = A.var("float18x64")')
        w(f'{f}a = A.cast(mvm_stream.pop(), "float18x64")')
        for k in range(1, PARTS):
            w(f'{f}b = A.cast(mvm_stream.pop(), "float18x64")')
            w(f'{f}c = A.cast(ks.pop(), "float18x64")')
            w(f"{f}b = b * c")
            w(f"{f}a = a + b")
        w(f'{f}c = A.cast(ks.pop(), "float18x64")')
        w(f"{f}a = a * c")
        w(f'{f}dpu_stream.push(A.cast(a, "float16x64"))')
        w(f"{e}with A.ODR():")
        w(f"{e}    o_l1[m, j2, {slot}] = dpu_stream.pop()")
        w(f'{j}A.waits("wd{slot}")')
    w(f"{i}axol.atomic.copy(o_l1, output=o)")
    w(f"{i}A.output(o)")
    return "\n".join(L) + "\n"


SC_MARK = 1234.5678  # placeholder column scale that locates the scales in a compiled constant pool


def template(K, I, M, out_dir, n_luts=2, Nd=0, sx_pad=1, chunks=1, band=False):
    """Compile the kernel for placeholder weights (random) and column scales (SC_MARK), and find the scales in
    its constant pool. Returns (axm path, constant pool bytes, offset of the scales). Nd: with down (Nd columns)."""
    import json
    import zipfile

    rng = np.random.default_rng(0)
    Wg = rng.integers(-127, 128, (K, I), dtype=np.int8)
    Wu = rng.integers(-127, 128, (K, I), dtype=np.int8)
    Wd = rng.integers(-127, 128, (I, Nd), dtype=np.int8) if Nd else None
    mark = np.full(I, SC_MARK, np.float32)
    axm = compile_(Wg, Wu, mark, mark, M, out_dir, n_luts, Wd=Wd, sx_pad=sx_pad, chunks=chunks, band=band)
    z = zipfile.ZipFile(axm)
    m = json.loads(z.read("model.json"))
    const = z.read(next(p["blob_file"] for p in m["memory_pools"] if p["name"] == "ddr_constant"))
    sc_bytes = np.full((I // 64, 2, 64), SC_MARK, np.float32).tobytes()
    off = const.find(sc_bytes)
    assert off >= 0 and const.find(sc_bytes, off + 1) < 0, "column scales not found once in the constant pool"
    assert const[:K * 2 * I] == layout(gu_order(Wg, Wu, chunks), band).tobytes(), "weights not first"
    return axm, const, off


def core_blob(const, sc_off, Wgu, s, c, cores, Wd=None, act_scale=1.0, chunks=1, band=False):
    """Core c's constant pool for one layer: gate/up int8 [K, 2 I_total] (gate columns, then up) and their column
    scales s [2 I_total]; the core takes intermediate columns [c I, (c + 1) I), I = I_total / cores. With down
    (int8 [I_total, H]) the core's rows of it follow, and up's scales are divided by act_scale (act's fixed scale:
    the card quantizes act / act_scale)."""
    K, N2 = Wgu.shape
    It = N2 // 2
    I = It // cores
    cols = slice(c * I, (c + 1) * I)
    Wg, Wu = Wgu[:, cols], Wgu[:, It:][:, cols]
    w = layout(np.ascontiguousarray(gu_order(Wg, Wu, chunks)), band).tobytes()
    if Wd is not None:
        w += layout(np.ascontiguousarray(Wd[cols]), band).tobytes()
    su = s[It:][cols] / act_scale
    sc = np.stack([s[:It][cols].reshape(-1, 64), su.reshape(-1, 64)], 1).astype(np.float32).tobytes()
    b = bytearray(const)
    b[:len(w)] = w
    b[sc_off:sc_off + len(sc)] = sc
    return bytes(b)


def compile_(Wg, Wu, sg, su, M, out_dir, n_luts=2, dbg=None, Wd=None, sx_pad=1, chunks=1, band=False):
    import axelera.compiler.alto.script as A
    import axelera.compiler.backend.tir.ops as tops
    from axelera.compiler.alto import axol
    from axelera.compiler.alto.compiler.config.config import AltoConfig
    from axelera.compiler.alto.compiler.driver import compile as alto_compile
    from axelera.config import HardwareGeneration

    K, I = Wg.shape
    out_dir = Path(out_dir)
    out_dir.mkdir(parents=True, exist_ok=True)
    src = source(K, I, M, n_luts, dbg, 0 if Wd is None else Wd.shape[1], sx_pad, chunks, band)
    (out_dir / "module_src.py").write_text(src)
    W = gu_order(Wg, Wu, chunks)
    kc = np.repeat(np.array(KC, np.float32)[:, None], 64, 1)
    sc = np.concatenate([silu_table(n_luts), kc, np.stack([sg.reshape(-1, 64), su.reshape(-1, 64)], 1)
                         .reshape(-1, 64)]).astype(np.float32)  # LUT rows, KC, then [block, gate/up, 64]
    wv = layout(W, band) if Wd is None else np.concatenate([layout(W, band), layout(Wd, band)])
    ns = {"A": A, "axol": axol, "tops": tops, "WVAL": wv, "SCVAL": sc}
    exec(compile(src, str(out_dir / "module_src.py"), "exec"), ns)
    extra = {"emit_atex_artifacts": True, "unpack_axm_archive": True} if os.environ.get("ATEX") else {}
    return alto_compile(ns["SwiGLU"], AltoConfig(output_dir=out_dir / "build", clean_output_dir=True,
                                                 generation=HardwareGeneration.OMEGA, num_cores=1,
                                                 enable_llm_support=True, **extra))


def reference(xh, xl, sx, Wg, Wu, sg, su, dbg=None):
    x = (xh.astype(np.float64) + xl / SPLIT_LO) * sx[:, None]
    g = (x @ Wg) * sg
    u = (x @ Wu) * su
    return {"u": u, "g": g, "silu": g / (1 + np.exp(-g))}.get(dbg, g / (1 + np.exp(-g)) * u)


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--K", type=int, default=2560)
    ap.add_argument("--I", type=int, default=2560)
    ap.add_argument("--rows", type=int, default=64)
    ap.add_argument("--luts", type=int, default=2)
    ap.add_argument("--compile-only", action="store_true")
    ap.add_argument("--dbg", choices=["u", "g", "silu", "q", "a", "qa"], help="output u, g or silu(g) instead of act")
    ap.add_argument("--Nd", type=int, default=0, help="the down projection on the card too, Nd columns")
    ap.add_argument("--chunks", type=int, default=1, help="gate/up and SwiGLU over this many chunks of I")
    ap.add_argument("--band", action="store_true", help="2 column blocks an IMC load (chunks of 2 columns)")
    ap.add_argument("--axm", help="run this program (made with the same options and --compile-only)")
    a = ap.parse_args()
    rng = np.random.default_rng(0)
    K, I, M = a.K, a.I, a.rows
    Wg = rng.integers(-127, 128, (K, I), dtype=np.int8)
    Wu = rng.integers(-127, 128, (K, I), dtype=np.int8)
    # scales so that g, u are O(1..5) like the model's
    sg = (rng.uniform(0.5, 1.5, I) / (127 * 127 * np.sqrt(K) / 3)).astype(np.float32)
    su = (rng.uniform(0.5, 1.5, I) / (127 * 127 * np.sqrt(K) / 3)).astype(np.float32)
    work = Path(tempfile.mkdtemp(prefix="swiglu-", dir=os.path.expanduser("~/plamo-metis") if not a.compile_only
                                 else None))
    t = time.time()
    Wd = rng.integers(-127, 128, (I, a.Nd), dtype=np.int8) if a.Nd else None
    sact = 4.0  # act's fixed scale (folded into up's column scales): act / sact stays well inside int8
    axm = a.axm or compile_(Wg, Wu, sg, su / sact if a.Nd else su, M, work, a.luts, a.dbg, Wd, chunks=a.chunks,
                            band=a.band)
    print(f"compile {time.time() - t:.0f}s: {axm}", flush=True)
    if a.compile_only:
        return
    from axelera.runtime import Context

    xh = rng.integers(-127, 128, (M, K), dtype=np.int8)
    xl = rng.integers(-127, 128, (M, K), dtype=np.int8)
    sx = rng.uniform(0.5, 2.0, M).astype(np.float32)
    x = np.empty((2 * M, K // 64, 64), np.int8)
    x[0::2], x[1::2] = xh.reshape(M, -1, 64), xl.reshape(M, -1, 64)
    sxb = np.repeat(sx[:, None], 64, 1).astype(np.float32)
    o = (np.zeros((3 * M * I // 64, 64), np.int8) if a.dbg == "q" else np.zeros((M * I // 64, 64), np.float16)
         if a.dbg in ("a", "qa") else
         np.zeros((M, (a.Nd or I) // 64, 64), np.float16))
    ctx = Context()
    dev = ctx.list_devices()[0]
    conn = ctx.device_connect(None, num_sub_devices=1)
    inst = conn.load_model_instance(ctx.load_model(str(axm)), num_sub_devices=1, aipu_cores=1)
    inst.run([x, sxb], [o])
    ctx.device_set_log_level(dev, "aicore0", "wrn")
    ctx.device_clear_log(dev, "aicore0")
    walls = []
    for _ in range(10):
        t = time.perf_counter()
        inst.run([x, sxb], [o])
        walls.append(time.perf_counter() - t)
    cyc = sorted(int(v) for v in re.findall(r"kernel_0 (\d+) cycles", ctx.device_peek_log(dev, "aicore0")))
    ref = reference(xh, xl, sx, Wg, Wu, sg, su, None if a.dbg in ("q", "a", "qa") else a.dbg)
    if a.dbg in ("a", "qa"):
        v = o.reshape(M, I).astype(np.float64)
        r = ref / sact
        bad = np.abs(v - r) > 0.01
        np.save(os.path.expanduser("~/plamo-metis/probe/act.npy"), v.reshape(-1, 64).astype(np.float32))
        print("a row0", v[0, :6], "ref/s", r[0, :6], "bad frac", bad.mean(), "bad v", v[bad][:6], "bad ref", r[bad][:6])
        return
    if a.dbg == "q":
        q = o.reshape(M, I // 64, 3, 64).transpose(0, 2, 1, 3).reshape(M, 3, I).astype(np.float64)
        v = q[:, 0] + q[:, 1] / SPLIT_LO + q[:, 2] / SPLIT_LO**2
        r = ref / sact
        print("q parts row0", q[0, :, :8], "ref/s*100", np.round(ref[0, :8] / sact * 100), "v", v[0, :6], "ref/s", r[0, :6])
        print("q: max err", np.abs(v - r).max(), "rel", np.abs(v - r).max() / np.abs(r).max(), flush=True)
        return
    if a.Nd:
        ref = (ref / sact) @ Wd.astype(np.float64) * OUT_SCALE
    y = o.reshape(M, a.Nd or I).astype(np.float64)
    if os.environ.get("SWDBG"):
        f = np.isfinite(y)
        print("finite", f.mean(), "corr", np.corrcoef(y[f], ref[f])[0, 1], "ratio", np.median(y[f] / ref[f]),
              "y", y[0, :6], "ref", ref[0, :6], flush=True)
    err = np.abs(y - ref)
    print(f"K={K} I={I} M={M}: wall {sorted(walls)[5] * 1e3:.2f} ms, kernel {cyc[len(cyc) // 2] / 800 if cyc else -1:.0f} us;"
          f" max abs err {err.max():.3e}, mean {err.mean():.3e}, ref |max| {np.abs(ref).max():.2f}, "
          f"rel {err.max() / np.abs(ref).max():.2e}", flush=True)


if __name__ == "__main__":
    main()
