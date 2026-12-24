#!/usr/bin/env python3
"""int8 GEMM programs for the Metis 113m in hand-written AxScript, for decode with the weights resident on the card.

`build(W, M, out_dir)` compiles y = x @ W for x [M, K] int8 (a host input) and W [K, N] int8 (a card-DDR constant):
- the int32 dot products come back as fp16, times OUT_SCALE (the host applies the activation and weight scales);
- N is split over the AI cores of one program (A.AICore), each core streaming its columns;
- each column block of 64 outputs is one contiguous DDR range (the weights are stored blocked): copied to L1,
  programmed into the IMC (at most 64 tiles of 64 x 64) and run on the M rows;
- K over 64 tiles (4096) is split into equal parts: the program returns one partial product per part, which the
  host sums (`run`).

    python metis_gemm.py K N M [--cores 4]       # build, run on random data, check, time
"""

import argparse
import os
import re
import tempfile
import time
from pathlib import Path

import numpy as np

OUT_SCALE = 2.0**-12
MAX_TILES = 64  # 64 x 64 int8 tiles the IMC holds
OUT_L1 = 1536 * 1024  # bytes of L1 for a core's output buffer
SPLIT_LO = 254.0  # a split input row's low int8 part is the high part's rounding residual times this


def parts_of(K):
    """The fewest equal K parts of at most MAX_TILES tiles."""
    assert K % 64 == 0, K
    KB = K // 64
    return next(p for p in range(-(-KB // MAX_TILES), KB + 1) if KB % p == 0)


def blocked(W, cores):
    """W [K, N] -> the constant layout: for part p, core c, block j: K/parts rows of 64 columns, contiguous."""
    K, N = W.shape
    P = parts_of(K)
    return np.ascontiguousarray(W.reshape(P, K // P, N // 64, 64).transpose(0, 2, 1, 3).reshape(-1, 1, 64))


def source(K, N, M, cores, unroll=False, out="float16", split=False, pipe=True, psum=False, n_out=None, sx_pad=0):
    """out: float16 (int32 sum -> float18 -> times OUT_SCALE -> fp16, ~10 bits) or float32 (the sum cast).
    split: the input has 2 M rows, a row's high int8 part in row 2 m and its low part in row 2 m + 1 (adjacent: an
    IFD loop stride must stay under 128 rows, so M rows apart would cap M at 64); one datapath runs
    both on the same IMC weights and the DPU returns (hi + lo / SPLIT_LO) * OUT_SCALE as one row (half the output
    of two separate rows to send back and convert).
    pipe: the next block's weights are copied DDR -> L1 (into the other of two slots) while this block computes,
    the SDK's weight pipeline (Omega: the prefetch goes out after this block's IMC load).
    psum (with pipe and split, K over MAX_TILES): the K parts are summed on the card, each part's DPU adding the
    output block so far (read back through IFD 1, fp16, zeroed first): one output row a row instead of one a part
    (the PCIe transfers, not the kernels, bound these GEMMs).
    n_out (1 core, pipe): the output declared n_out columns wide, this program's N columns its first: placed at a
    column offset, cores' programs write one row-major output together (`fused_build.py`'s o).
    sx_pad (split, no psum): a second input sx [M, sx_pad] f32 after x, a row's scale in word 0; the outputs are
    times it (`fused_build.py`'s qkv: the host then needs no row scales)."""
    od = out + "x64"
    P, NB = parts_of(K), N // 64
    psum = psum and P > 1
    assert not psum or (pipe and split and not unroll), "psum needs pipe and split"
    PO = 1 if psum else P  # output row groups
    KP, KBP = K // P, K // 64 // P
    assert NB % cores == 0, (N, cores)
    per = NB // cores
    esz = 2 if out == "float16" else 4
    # output columns a pass of the block loop: the L1 output buffer stays under OUT_L1 (an LM head's 26880 columns
    # a core at 128 rows would be 6.9 MB, over the 4 MB of L1), copied to DDR after each pass
    ch = per if unroll else max(d for d in range(1, per + 1) if per % d == 0 and PO * M * d * 64 * esz <= OUT_L1
                                and (d % 2 == 0 or not pipe))
    assert n_out is None or (pipe and not unroll and cores == 1 and n_out % 128 == 0), n_out
    oshape = (f"({PO * M}, {(n_out or N) // 128}, 2)" if pipe and not unroll
              else f"({P * M}, {NB})")  # same bytes
    lines = [f'        o = A.alloc_buffer({oshape}, "{od}", scope=A.DDR)',
             '        w = A.alloc_constant(WVAL, dtype="int8x64", scope=A.DDR)']
    if psum:  # after the weights in the constant pool (axm_graph.merge_sharded keeps a kernel's constant tail)
        lines += [f'        z = A.alloc_constant(np.zeros(({M}, {ch // 2}, 2, 64), np.float16), dtype="{od}", '
                  'scope=A.DDR)']

    def block(ind, t, r0, col, load=True):
        """DDR rows r0 .. r0 + KP (one 64-column block of one K part) -> L1 -> IMC -> M rows -> o_l1[:, col]."""
        ld = [f"{ind}axol.atomic.copy(w[{r0}:{r0} + {KP}, 0:1], output=w_l1{t})",
              f"{ind}w_imc{t} = axol.atomic.load_imc(w_l1{t})"] if load else []
        if split:
            return ld + [f"{ind}for m in A.serial({M}):",
                    f"{ind}    with A.Datapath(kind=A.DP_MVMEXE):",
                    f'{ind}        ifd_stream = A.decl_stream("int8x64")',
                    f'{ind}        mvm_stream = A.decl_stream("int32x64")',
                    f'{ind}        dpu_stream = A.decl_stream("{od}")',
                    f"{ind}        for h in A.serial(2):",
                    f"{ind}            for kb in A.serial({KBP}):",
                    f"{ind}                with A.IFD(num=0):",
                    f"{ind}                    ifd_stream.push(s[2 * m + h, {col[1]} + kb])",
                    f"{ind}        for h in A.serial(2):",  # a MatMul block is exactly reset, reduce, push
                    f"{ind}            with A.pseudo.MatMul():",
                    f"{ind}                acc = A.mvm_accumulator()",
                    f"{ind}                A.reset_accumulator(acc)",
                    f"{ind}                for kb in A.serial({KBP}):",
                    f"{ind}                    acc += A.mvm_1x1(ifd_stream.pop(), w_imc{t}[kb, 0])",
                    f"{ind}                mvm_stream.push(acc)",
                    *([f'{ind}        prev_stream = A.decl_stream("{od}")',
                       f"{ind}        with A.IFD(num=1):",
                       f"{ind}            prev_stream.push(o_l1[m, {col[2]}])"] if psum else []),
                    *([f'{ind}        sx_stream = A.decl_stream("float32x64")',
                       f"{ind}        with A.IFD(num=1):",
                       f"{ind}            sx_stream.push(sxl[m, 0])"] if sx_pad else []),
                    f"{ind}        with A.DPU():",
                    # the DPU takes its registers declared first, then one operation a statement
                    f'{ind}            a = A.var("float18x64")',
                    f'{ind}            b = A.var("float18x64")',
                    f'{ind}            a = A.cast(mvm_stream.pop(), "float18x64")',
                    f'{ind}            b = A.cast(mvm_stream.pop(), "float18x64")',
                    f'{ind}            b = b * A.cast({1.0 / SPLIT_LO}, "float18x64")',
                    f'{ind}            a = a + b',
                    f'{ind}            a = a * A.cast({OUT_SCALE}, "float18x64")',
                    *([f'{ind}            b = A.cast(prev_stream.pop(), "float18x64")',
                       f'{ind}            a = a + b'] if psum else []),
                    *([f'{ind}            b = A.cast(sx_stream.pop(), "float18x64")',
                       f'{ind}            a = a * b'] if sx_pad else []),
                    f'{ind}            dpu_stream.push(A.cast(a, "{od}"))',
                    f"{ind}        with A.ODR():",
                    f"{ind}            o_l1[{col[0]} + m, {col[2]}] = dpu_stream.pop()"]
        return ld + [f"{ind}for m in A.serial({M}):",
                f"{ind}    with A.Datapath(kind=A.DP_MVMEXE):",
                f'{ind}        ifd_stream = A.decl_stream("int8x64")',
                f'{ind}        mvm_stream = A.decl_stream("int32x64")',
                f'{ind}        dpu_stream = A.decl_stream("{od}")',
                f"{ind}        for kb in A.serial({KBP}):",
                f"{ind}            with A.IFD(num=0):",
                f"{ind}                ifd_stream.push(s[m, {col[1]} + kb])",
                f"{ind}        with A.pseudo.MatMul():",
                f"{ind}            acc = A.mvm_accumulator()",
                f"{ind}            A.reset_accumulator(acc)",
                f"{ind}            for kb in A.serial({KBP}):",
                f"{ind}                acc += A.mvm_1x1(ifd_stream.pop(), w_imc{t}[kb, 0])",
                f"{ind}            mvm_stream.push(acc)",
                f"{ind}        with A.DPU():",
                *([f'{ind}            dpu_stream.push(A.cast(mvm_stream.pop(), "{od}"))'] if out != "float16" else [
                    f'{ind}            v = A.var("float18x64")',
                    f'{ind}            v = A.cast(mvm_stream.pop(), "float18x64")',
                    f'{ind}            dpu_stream.push(A.cast(v * A.cast({OUT_SCALE}, "float18x64"), "float16x64"))']),
                f"{ind}        with A.ODR():",
                f"{ind}            o_l1[{col[0]} + m, {col[2]}] = dpu_stream.pop()"]

    for c in range(cores):
        ind = "            " if cores > 1 else "        "
        blk = [f'{ind}s = A.alloc_buffer(({2 * M if split else M}, {K // 64}), "int8x64", scope=A.L1)',
               f"{ind}axol.atomic.copy(x, output=s)",
               f'{ind}o_l1 = A.alloc_buffer(({P * M}, {ch}), "{od}", scope=A.L1)']  # blk[2]: replaced with pipe
        if sx_pad:
            blk += [f'{ind}sxl = A.alloc_buffer(({M}, 1), "float32x64", scope=A.L1)',
                    f"{ind}axol.atomic.copy(sx[:, 0:1], output=sxl)"]
        if unroll:
            for p in range(P):
                for j in range(per):
                    t = f"_{p}_{j}"
                    blk += [f'{ind}w_l1{t} = A.alloc_buffer(({KP}, 1), "int8x64", scope=A.L1)']
                    blk += block(ind, t, (p * NB + c * per + j) * KP, (p * M, p * KBP, j))
            blk += [f"{ind}axol.atomic.copy(o_l1, output=o[0:{P * M}, {c * per}:{(c + 1) * per}])"]
        else:
            # one loop over the K parts and blocks: compact code (a core's code memory holds few unrolled kernels)
            if pipe:
                T = P * ch
                assert ch % 2 == 0, (per, ch)

                def at(t):  # DDR row of block t (flat over the K parts and the pass's blocks) of pass q
                    return f"((({t}) // {ch}) * {NB} + {c * per} + q * {ch} + ({t}) % {ch}) * {KP}"
                i2 = ind + "            "
                blk += [f'{ind}w_l1a = A.alloc_buffer(({KP}, 1), "int8x64", scope=A.L1)',
                        f'{ind}w_l1b = A.alloc_buffer(({KP}, 1), "int8x64", scope=A.L1)',
                        f"{ind}w_imc = A.alloc_imc(({KBP}, 1))",
                        f"{ind}for q in A.serial({per // ch}):",
                        *([f"{ind}    axol.atomic.copy(z, output=o_l1)"] if psum else []),
                        f'{ind}    axol.atomic.copy(w[{at(0)}:{at(0)} + {KP}, 0:1], output=w_l1a, id="wl_first", channel=1)',
                        f'{ind}    A.waits("wl_first")',
                        f"{ind}    for p, j2 in A.grid({P}, {ch // 2}):"]
                # two blocks a trip, one a slot: program the IMC from this slot, start the next block's copy into
                # the other slot (Omega: after the IMC load), compute, wait the copy. The slot is o_l1's last axis
                # (two blocks writing one buffer must index it alike)
                for slot in range(2):
                    nxt = f"A.min(p * {ch} + 2 * j2 + {slot + 1}, {T - 1})"
                    blk += [f"{i2}axol.atomic.load_imc(w_l1{'ab'[slot]}, imc=w_imc)",
                            f"{i2}axol.atomic.copy(w[{at(nxt)}:{at(nxt)} + {KP}, 0:1], output=w_l1{'ba'[slot]}, "
                            f'id="wl{slot}", channel=1)']
                    blk += block(i2, "", None, ("0" if psum else f"p * {M}", f"p * {KBP}", f"j2, {slot}"),
                                 load=False)
                    blk += [f'{i2}A.waits("wl{slot}")']
                blk[2] = f'{ind}o_l1 = A.alloc_buffer(({PO * M}, {ch // 2}, 2), "{od}", scope=A.L1)'
                blk += [f"{ind}    axol.atomic.copy(o_l1, output=o[0:{PO * M}, ({c * per} + q * {ch}) // 2:"
                        f"({c * per} + q * {ch} + {ch}) // 2, 0:2])"]
            else:
                blk += [f'{ind}w_l1 = A.alloc_buffer(({KP}, 1), "int8x64", scope=A.L1)',
                        f"{ind}for q in A.serial({per // ch}):",
                        f"{ind}    for p, j in A.grid({P}, {ch}):"]
                blk += block(ind + "        ", "", f"(p * {NB} + {c * per} + q * {ch} + j) * {KP}",
                             (f"p * {M}", f"p * {KBP}", "j"))
                blk += [f"{ind}    axol.atomic.copy(o_l1, output=o[0:{P * M}, {c * per} + q * {ch}:{c * per} + q * {ch} + {ch}])"]
        if cores > 1:
            blk += [f"{ind}A.barrier(" + ", ".join(str(i) for i in range(cores)) + ")"]
            lines += [f"        with A.AICore(core={c}):"] + blk
        else:
            lines += blk
    lines += ["        A.output(o)"]
    return ("@A.ir_module\nclass Gemm:\n    @A.prim_func\n"
            f'    def main(x: A.Buffer(({2 * M if split else M}, {K // 64}), "int8x64", scope=A.DDR)'
            + (f', sx: A.Buffer(({M}, {sx_pad}), "float32x64", scope=A.DDR)' if sx_pad else "") + "):\n"
            + "\n".join(lines) + "\n")


def build(W, M, out_dir, cores=4, unroll=False, out="float16", split=False, pipe=True, psum=False, n_out=None,
          sx_pad=0):
    """Compile the GEMM program for W [K, N] int8 and M rows; returns the .axm path."""
    import axelera.compiler.alto.script as A
    from axelera.compiler.alto import axol
    from axelera.compiler.alto.compiler.config.config import AltoConfig
    from axelera.compiler.alto.compiler.driver import compile as alto_compile
    from axelera.config import HardwareGeneration

    K, N = W.shape
    out_dir = Path(out_dir)
    out_dir.mkdir(parents=True, exist_ok=True)
    assert not sx_pad or (split and not (psum and parts_of(K) > 1)), "sx_pad: split, IFD 1 free"
    src = source(K, N, M, cores, unroll, out, split, pipe, psum, n_out, sx_pad)
    (out_dir / "module_src.py").write_text(src)
    ns = {"A": A, "axol": axol, "np": np, "WVAL": blocked(W, cores)}
    exec(compile(src, str(out_dir / "module_src.py"), "exec"), ns)
    return alto_compile(ns["Gemm"], AltoConfig(output_dir=out_dir / "build", clean_output_dir=True,
                                               generation=HardwareGeneration.OMEGA, num_cores=cores,
                                               enable_llm_support=True))


def core_blobs(W, cores):
    """The per-core constant blobs of W [K, N] for axm_graph.merge_sharded: core c gets columns
    [c N / cores, (c + 1) N / cores), in the blocked layout of a 1-core program for that share."""
    K, N = W.shape
    n = N // cores
    return [blocked(np.ascontiguousarray(W[:, c * n:(c + 1) * n]), 1).tobytes() for c in range(cores)]


class Program:
    """A loaded GEMM program: run(xq [rows <= M, K] int8) -> [rows, N] float32 (the summed partials, times
    OUT_SCALE for a float32 program too)."""

    def __init__(self, conn, ctx, axm, K, N, M, cores=4, out="float16", split=False, psum=False):
        self.K, self.N, self.M, self.P, self.split = K, N, M, 1 if psum else parts_of(K), split
        self.inst = conn.load_model_instance(ctx.load_model(str(axm)), num_sub_devices=cores, aipu_cores=cores)
        self.x = np.zeros((2 * M if split else M, K // 64, 64), np.int8)
        self.o = np.zeros((self.P * M, N // 64, 64), np.float16 if out == "float16" else np.float32)
        self.scale = 1.0 if out == "float16" else OUT_SCALE

    def run(self, xq, lo=None):
        rows = xq.shape[0]
        if self.split:
            self.x[0:2 * rows:2] = xq.reshape(rows, -1, 64)
            self.x[1:2 * rows:2] = lo.reshape(rows, -1, 64)
        else:
            self.x[:rows] = xq.reshape(rows, -1, 64)
        self.inst.run([self.x], [self.o])
        y = self.o.reshape(self.P, self.M, self.N)[:, :rows].astype(np.float64)
        return (y.sum(0) * self.scale).astype(np.float32)


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("K", type=int)
    ap.add_argument("N", type=int)
    ap.add_argument("M", type=int)
    ap.add_argument("--cores", type=int, default=4)
    ap.add_argument("--calls", type=int, default=30)
    ap.add_argument("--unroll", action="store_true", help="one straight-line block a column block (large code)")
    ap.add_argument("--out", default="float16", choices=["float16", "float32"])
    ap.add_argument("--split", action="store_true", help="hi/lo input rows combined on the card")
    ap.add_argument("--no-pipe", action="store_true", help="no weight prefetch under the compute")
    ap.add_argument("--psum", action="store_true", help="K parts summed on the card")
    a = ap.parse_args()
    from axelera.runtime import Context

    rng = np.random.default_rng(0)
    W = rng.integers(-127, 128, (a.K, a.N), dtype=np.int8)
    x = rng.integers(-127, 128, (a.M, a.K), dtype=np.int8)
    work = Path(tempfile.mkdtemp(prefix="gemm-", dir=os.path.expanduser("~/plamo-metis")))
    t = time.time()
    axm = build(W, a.M, work, a.cores, a.unroll, a.out, a.split, not a.no_pipe, a.psum)
    print(f"compile {time.time() - t:.0f}s", flush=True)
    ctx = Context()
    conn = ctx.device_connect(None, num_sub_devices=a.cores)
    prog = Program(conn, ctx, axm, a.K, a.N, a.M, a.cores, a.out, a.split, a.psum)
    lo = rng.integers(-127, 128, (a.M, a.K), dtype=np.int8)
    dev = ctx.list_devices()[0]
    for _ in range(3):
        y = prog.run(x, lo)
    ctx.device_set_log_level(dev, "aicore0", "wrn")
    ctx.device_clear_log(dev, "aicore0")
    walls = []
    for _ in range(a.calls):
        t = time.perf_counter()
        y = prog.run(x, lo)
        walls.append(time.perf_counter() - t)
    cyc = sorted(int(v) for v in re.findall(r"ai_core_kernel_0 (\d+) cycles", ctx.device_peek_log(dev, "aicore0")))
    ref = (x.astype(np.int64) @ W.astype(np.int64)) * OUT_SCALE
    if a.split:
        ref = ref + (lo.astype(np.int64) @ W.astype(np.int64)) * OUT_SCALE / SPLIT_LO
    rel = np.abs(y - ref).max() / np.abs(ref).max()
    wall = sorted(walls)[len(walls) // 2]
    dev_us = cyc[len(cyc) // 2] / 800 if cyc else float("nan")
    print(f"K={a.K} N={a.N} M={a.M} cores={a.cores} parts={parts_of(a.K)}: wall {wall * 1e3:.3f} ms, core0 kernel "
          f"{dev_us:.0f} us, {a.K * a.N / wall / 1e9:.1f} GB/s by wall; max rel err {rel:.2e}", flush=True)


if __name__ == "__main__":
    main()
