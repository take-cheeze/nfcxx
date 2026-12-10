#!/usr/bin/env python3
"""The gate/up projection with SwiGLU on the card, for one AI core's share of the MLP's intermediate columns.

act = silu(x @ Wg * sg) * (x @ Wu * su) for x [M, K] (hi/lo int8 rows and a per-row scale sx, as metis_gemm's
split programs take them) and the core's I columns of gate and up (int8, per-column scales sg / su):
- per 64-column gate block, then per up block: the IMC dot of the hi and lo rows, combined and times the row scale
  sx[m] (IFD 1) on the DPU, into L1 (g and u of a column block side by side, float32);
- one elementwise datapath: (g, u) pairs through IFD 0 and their column scales through IFD 1, silu(g) by the SDK's
  chained piecewise-linear SiLU table (`llm.luts.generate_lut_table`), times u: act, fp16 [M, I] (half the output
  of returning gate and up).
The per-layer column scales sit in the constant pool after the weights (`SC_MARK` locates them in a compiled
placeholder; `core_blob` patches weights and scales into a copy of that pool for each graph).

    python swiglu_kernel.py [--rows 64]     # build for random weights, run on the card, check against numpy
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
from metis_gemm import SPLIT_LO, blocked  # noqa: E402

SILU_RANGE = (-6.0, 6.0)


def silu_table(n_luts):
    sys.path.insert(0, os.path.expanduser("~/voyager-sdk/model_axscript"))
    from llm.luts import generate_lut_table

    return generate_lut_table("silu", *SILU_RANGE, n_luts).astype(np.float32)


def source(K, I, M, n_luts=2, dbg=None):
    """dbg: u, g or silu: output that instead of act."""
    KB, NB = K // 64, I // 64
    assert KB <= 64, K  # one IMC load a column block
    L = []
    w = L.append
    w("@A.ir_module\nclass SwiGLU:\n    @A.prim_func")
    w(f'    def main(x: A.Buffer(({2 * M}, {KB}), "int8x64", scope=A.DDR), '
      f'sx: A.Buffer(({M},), "float32x64", scope=A.DDR)):')
    i = "        "
    w(f'{i}o = A.alloc_buffer(({M}, {NB}), "float16x64", scope=A.DDR)')
    w(f'{i}wt = A.alloc_constant(WVAL, dtype="int8x64", scope=A.DDR)')
    w(f'{i}sc = A.alloc_constant(SCVAL, dtype="float32x64", scope=A.DDR)')
    w(f'{i}lt = A.alloc_constant(LUTVAL, dtype="float32x64", scope=A.DDR)')
    w(f'{i}s = A.alloc_buffer(({2 * M}, {KB}), "int8x64", scope=A.L1)')
    w(f"{i}axol.atomic.copy(x, output=s)")
    w(f'{i}sxl = A.alloc_buffer(({M},), "float32x64", scope=A.L1)')
    w(f"{i}axol.atomic.copy(sx, output=sxl)")
    w(f'{i}scl = A.alloc_buffer(({NB}, 2), "float32x64", scope=A.L1)')  # sg, su of block j adjacent
    w(f"{i}axol.atomic.copy(sc, output=scl)")
    w(f'{i}lut = A.alloc_buffer(({n_luts},), "float32x64", scope=A.L1)')
    w(f"{i}axol.atomic.copy(lt, output=lut)")
    w(f'{i}gu_l1 = A.alloc_buffer(({M}, {NB}, 2), "float32x64", scope=A.L1)')  # g, u of (m, j) adjacent
    w(f'{i}o_l1 = A.alloc_buffer(({M}, {NB}), "float16x64", scope=A.L1)')
    w(f'{i}w_l1 = A.alloc_buffer(({K}, 1), "int8x64", scope=A.L1)')
    # phases 0 / 1: the gate / up dot products (hi + lo / SPLIT_LO) of each column block -> g_l1 / u_l1
    for ph in range(2):
        w(f"{i}for j in A.serial({NB}):")
        j = i + "    "
        w(f"{j}axol.atomic.copy(wt[({ph * NB} + j) * {K}:({ph * NB} + j) * {K} + {K}, 0:1], output=w_l1)")
        w(f"{j}w_imc = axol.atomic.load_imc(w_l1)")
        w(f"{j}for m in A.serial({M}):")
        d = j + "    "
        w(f"{d}with A.Datapath(kind=A.DP_MVMEXE):")
        e = d + "    "
        w(f'{e}ifd_stream = A.decl_stream("int8x64")')
        w(f'{e}mvm_stream = A.decl_stream("int32x64")')
        w(f'{e}dpu_stream = A.decl_stream("float32x64")')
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
        w(f"{e}    sxs.push(sxl[m])")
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
        w(f'{f}dpu_stream.push(A.cast(a, "float32x64"))')
        w(f"{e}with A.ODR():")
        w(f"{e}    gu_l1[m, j, {ph}] = dpu_stream.pop()")
    # phase 2: one elementwise datapath: (g, u) pairs through IFD 0, the pairs of column scales through IFD 1 (one
    # buffer a port), silu by the SDK's chained LUT
    w(f"{i}with A.Datapath():")
    e = i + "    "
    w(f'{e}vs = A.decl_stream("float32x64")')
    w(f'{e}ss = A.decl_stream("float32x64")')
    w(f'{e}os = A.decl_stream("float16x64")')
    w(f"{e}for m, j, t in A.grid({M}, {NB}, 2):")
    w(f"{e}    with A.IFD(num=0):")
    w(f"{e}        vs.push(gu_l1[m, j, t])")
    w(f"{e}for m, j, t in A.grid({M}, {NB}, 2):")
    w(f"{e}    with A.IFD(num=1):")
    w(f"{e}        ss.push(scl[j, t])")
    w(f"{e}with A.DPU():")
    f = e + "    "
    for r in ("g", "u", "t", "r"):
        w(f'{f}{r} = A.var("float18x64")')
    w(f"{f}for m in A.serial({M * NB}):")
    h = f + "    "
    w(f'{h}g = A.cast(vs.pop(), "float18x64")')
    w(f'{h}t = A.cast(ss.pop(), "float18x64")')
    w(f"{h}g = g * t")
    w(f'{h}u = A.cast(vs.pop(), "float18x64")')
    w(f'{h}t = A.cast(ss.pop(), "float18x64")')
    w(f"{h}u = u * t")
    w(f'{h}r = tops.lut(g, A.cast(lut[0], "float18x64"))')
    for k in range(1, n_luts):
        w(f'{h}t = tops.lut(g, A.cast(lut[{k}], "float18x64"))')
        w(f"{h}r = r + t")
    w(f"{h}" + {"g": "r = g", "u": "r = u", "silu": "r = r"}.get(dbg, "r = r * u"))
    w(f'{h}os.push(A.cast(r, "float16x64"))')
    w(f"{e}for m, j in A.grid({M}, {NB}):")
    w(f"{e}    with A.ODR():")
    w(f"{e}        o_l1[m, j] = os.pop()")
    w(f"{i}axol.atomic.copy(o_l1, output=o)")
    w(f"{i}A.output(o)")
    return "\n".join(L) + "\n"


SC_MARK = 1234.5678  # placeholder column scale that locates the scales in a compiled constant pool


def template(K, I, M, out_dir, n_luts=2):
    """Compile the kernel for placeholder weights (random) and column scales (SC_MARK), and find the scales in
    its constant pool. Returns (axm path, constant pool bytes, offset of the scales)."""
    import json
    import zipfile

    rng = np.random.default_rng(0)
    Wg = rng.integers(-127, 128, (K, I), dtype=np.int8)
    Wu = rng.integers(-127, 128, (K, I), dtype=np.int8)
    mark = np.full(I, SC_MARK, np.float32)
    axm = compile_(Wg, Wu, mark, mark, M, out_dir, n_luts)
    z = zipfile.ZipFile(axm)
    m = json.loads(z.read("model.json"))
    const = z.read(next(p["blob_file"] for p in m["memory_pools"] if p["name"] == "ddr_constant"))
    sc_bytes = np.full((I // 64, 2, 64), SC_MARK, np.float32).tobytes()
    off = const.find(sc_bytes)
    assert off >= 0 and const.find(sc_bytes, off + 1) < 0, "column scales not found once in the constant pool"
    assert const[:K * 2 * I] == blocked(np.concatenate([Wg, Wu], 1), 1).tobytes(), "weights not first"
    return axm, const, off


def core_blob(const, sc_off, Wgu, s, c, cores):
    """Core c's constant pool for one layer: gate/up int8 [K, 2 I_total] (gate columns, then up) and their column
    scales s [2 I_total]; the core takes intermediate columns [c I, (c + 1) I), I = I_total / cores."""
    K, N2 = Wgu.shape
    It = N2 // 2
    I = It // cores
    cols = slice(c * I, (c + 1) * I)
    Wg, Wu = Wgu[:, cols], Wgu[:, It:][:, cols]
    w = blocked(np.ascontiguousarray(np.concatenate([Wg, Wu], 1)), 1).tobytes()
    sc = np.stack([s[:It][cols].reshape(-1, 64), s[It:][cols].reshape(-1, 64)], 1).astype(np.float32).tobytes()
    b = bytearray(const)
    b[:len(w)] = w
    b[sc_off:sc_off + len(sc)] = sc
    return bytes(b)


def compile_(Wg, Wu, sg, su, M, out_dir, n_luts=2, dbg=None):
    import axelera.compiler.alto.script as A
    import axelera.compiler.backend.tir.ops as tops
    from axelera.compiler.alto import axol
    from axelera.compiler.alto.compiler.config.config import AltoConfig
    from axelera.compiler.alto.compiler.driver import compile as alto_compile
    from axelera.config import HardwareGeneration

    K, I = Wg.shape
    out_dir = Path(out_dir)
    out_dir.mkdir(parents=True, exist_ok=True)
    src = source(K, I, M, n_luts, dbg)
    (out_dir / "module_src.py").write_text(src)
    W = np.concatenate([Wg, Wu], 1)
    sc = np.stack([sg.reshape(-1, 64), su.reshape(-1, 64)], 1).astype(np.float32)  # [block, gate/up, 64]
    ns = {"A": A, "axol": axol, "tops": tops, "WVAL": blocked(W, 1), "SCVAL": sc, "LUTVAL": silu_table(n_luts)}
    exec(compile(src, str(out_dir / "module_src.py"), "exec"), ns)
    return alto_compile(ns["SwiGLU"], AltoConfig(output_dir=out_dir / "build", clean_output_dir=True,
                                                 generation=HardwareGeneration.OMEGA, num_cores=1,
                                                 enable_llm_support=True))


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
    ap.add_argument("--dbg", choices=["u", "g", "silu"], help="output u, g or silu(g) instead of act")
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
    axm = compile_(Wg, Wu, sg, su, M, work, a.luts, a.dbg)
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
    o = np.zeros((M, I // 64, 64), np.float16)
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
    ref = reference(xh, xl, sx, Wg, Wu, sg, su, a.dbg)
    y = o.reshape(M, I).astype(np.float64)
    err = np.abs(y - ref)
    print(f"K={K} I={I} M={M}: wall {sorted(walls)[5] * 1e3:.2f} ms, kernel {cyc[len(cyc) // 2] / 800 if cyc else -1:.0f} us;"
          f" max abs err {err.max():.3e}, mean {err.mean():.3e}, ref |max| {np.abs(ref).max():.2f}, "
          f"rel {err.max() / np.abs(ref).max():.2e}", flush=True)


if __name__ == "__main__":
    main()
