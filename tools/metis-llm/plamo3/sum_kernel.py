#!/usr/bin/env python3
"""Sum the cores' partial outputs on the card, as a second kernel of a graph (`axm_graph.merge_sharded`, `post`).

The whole-MLP graph returns each core's partial down product [M, H] fp16: four of them, 1.3 MB at 64 rows over a
~0.75 GB/s link. With this kernel after it in every core's call list, core c waits for all cores (`c2c_barrier`,
patched into the kernel's C), then sums column blocks [c Q, (c + 1) Q) of the four partials, Q = H / 64 / cores: the
graph returns [core][M, Q] fp16, the summed [M, H] in column quarters (a quarter of the bytes).

The kernel is compiled once for core 0's view: input [cores, M, H / 64] fp16 read at blocks [0, Q); core c gets the
partials' pool at an offset of c Q blocks (the pool is padded for it).

    python sum_kernel.py [--rows 64] [--H 2560]   # build, run on one core with the barrier patched out, check
"""

import argparse
import os
import re
import sys
import tempfile
import time
from pathlib import Path

import numpy as np

BARRIER = "c2c_barrier"


def source(M, NBt, Q, cores):
    L = []
    w = L.append
    w("@A.ir_module\nclass Sum:\n    @A.prim_func")
    w(f'    def main(x: A.Buffer(({cores}, {M}, {NBt}), "float16x64", scope=A.DDR)):')
    i = "        "
    w(f'{i}o = A.alloc_buffer(({M}, {Q}), "float16x64", scope=A.DDR)')
    w(f'{i}s = A.alloc_buffer(({cores}, {M}, {Q}), "float16x64", scope=A.L1)')
    w(f"{i}axol.atomic.copy(x[:, :, 0:{Q}], output=s)")
    w(f'{i}o_l1 = A.alloc_buffer(({M}, {Q}), "float16x64", scope=A.L1)')
    w(f"{i}with A.Datapath():")
    e = i + "    "
    w(f'{e}vs = A.decl_stream("float16x64")')
    w(f'{e}os = A.decl_stream("float16x64")')
    w(f"{e}for m, j, p in A.grid({M}, {Q}, {cores}):")
    w(f"{e}    with A.IFD(num=0):")
    w(f"{e}        vs.push(s[p, m, j])")
    w(f"{e}with A.DPU():")
    f = e + "    "
    w(f'{f}a = A.var("float18x64")')
    w(f'{f}b = A.var("float18x64")')
    w(f"{f}for n in A.serial({M * Q}):")
    h = f + "    "
    w(f'{h}a = A.cast(vs.pop(), "float18x64")')
    for _ in range(cores - 1):
        w(f'{h}b = A.cast(vs.pop(), "float18x64")')
        w(f"{h}a = a + b")
    w(f'{h}os.push(A.cast(a, "float16x64"))')
    w(f"{e}for m, j in A.grid({M}, {Q}):")
    w(f"{e}    with A.ODR():")
    w(f"{e}        o_l1[m, j] = os.pop()")
    w(f"{i}axol.atomic.copy(o_l1, output=o)")
    w(f"{i}A.output(o)")
    return "\n".join(L) + "\n"


def compile_(M, H, cores, out_dir):
    import axelera.compiler.alto.script as A
    from axelera.compiler.alto import axol
    from axelera.compiler.alto.compiler.config.config import AltoConfig
    from axelera.compiler.alto.compiler.driver import compile as alto_compile
    from axelera.config import HardwareGeneration

    NBt = H // 64
    Q = NBt // cores
    out_dir = Path(out_dir)
    out_dir.mkdir(parents=True, exist_ok=True)
    src = source(M, NBt, Q, cores)
    (out_dir / "module_src.py").write_text(src)
    ns = {"A": A, "axol": axol}
    exec(compile(src, str(out_dir / "module_src.py"), "exec"), ns)
    return alto_compile(ns["Sum"], AltoConfig(output_dir=out_dir / "build", clean_output_dir=True,
                                              generation=HardwareGeneration.OMEGA, num_cores=1))


def add_barrier(src, kernel, cores):
    """The kernel's C with c2c_init + c2c_barrier(cores) at the top of the kernel function: every core's earlier call
    in the graph (its partial) is done before any core reads the partials."""
    m = re.search(r"int\s+" + re.escape(kernel) + r"\s*\(\s*uint32_t\s+\w+\s*,\s*uint64_t\s+\w+\s*\[\s*\]\s*\)\s*\{",
                  src)
    assert m, f"kernel function {kernel} not found"
    inc = "" if "#include <c2c.h>" in src else "#include <c2c.h>\n"
    body = (f"\n  if (c2c_init() != 0) {{ return -1; }}\n  {BARRIER}({cores});\n")
    return inc + src[:m.end()] + body + src[m.end():]


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--rows", type=int, default=64)
    ap.add_argument("--H", type=int, default=2560)
    ap.add_argument("--cores", type=int, default=4)
    a = ap.parse_args()
    M, H, C = a.rows, a.H, a.cores
    work = Path(tempfile.mkdtemp(prefix="sum-"))
    t = time.time()
    axm = compile_(M, H, C, work)
    print(f"compile {time.time() - t:.0f}s: {axm}", flush=True)
    from axelera.runtime import Context

    rng = np.random.default_rng(0)
    x = rng.normal(0, 4, (C, M, H // 64, 64)).astype(np.float16)
    o = np.zeros((M, H // 64 // C, 64), np.float16)
    ctx = Context()
    conn = ctx.device_connect(None, num_sub_devices=1)
    inst = conn.load_model_instance(ctx.load_model(str(axm)), num_sub_devices=1, aipu_cores=1)
    inst.run([x], [o])
    ref = x.astype(np.float64).sum(0)[:, :H // 64 // C]
    err = np.abs(o.astype(np.float64) - ref)
    print(f"M={M} H={H}: core 0's quarter, max abs err {err.max():.3e}, ref |max| {np.abs(ref).max():.2f}", flush=True)


if __name__ == "__main__":
    sys.exit(main())
