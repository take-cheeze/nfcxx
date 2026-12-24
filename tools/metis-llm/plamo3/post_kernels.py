#!/usr/bin/env python3
"""Second kernels of a graph (`axm_graph.merge_sharded`, `post`): they run on every core after the graph's kernel,
over its output, which stays on the card (a scratch pool), so less of it crosses PCIe (~0.75 GB/s).

- sum: the whole-MLP graph's cores each make a partial down product [M, H] fp16, 1.3 MB at 64 rows. Core c waits for
  all cores (`c2c_barrier`, patched into the kernel's C as the SDK's multicore wrapper does), then sums column blocks
  [c Q, (c + 1) Q) of the four partials, Q = H / 64 / cores: the graph returns [core][M, Q] fp16, the summed [M, H]
  in column quarters. Compiled for core 0's view (input [cores, M, H / 64], blocks [0, Q) read); core c gets the
  partials at an offset of c Q blocks.
- gmax: the LM head's logits (13.8 MB at 64 rows). Core c times its columns' scales and takes the maximum of each
  lane over groups of GB column blocks: [M, G, 64] a core, G = (its blocks) / GB. The host then knows the group and
  lane of a row's best logits and recomputes only those columns (`Hybrid.head_argmax`). No barrier: a core reads
  its own output.

    python post_kernels.py sum  [--rows 64] [--H 2560]          # build, run on one core (no barrier), check
    python post_kernels.py gmax [--rows 64] [--N 26880] [--gb 42]
"""

import argparse
import re
import sys
import tempfile
import time
from pathlib import Path

import numpy as np

BARRIER = "c2c_barrier"
SC_MARK = 1234.5678  # placeholder column scale: locates the scales in a compiled constant pool


def sum_source(M, NBt, Q, cores):
    L = []
    w = L.append
    w("@A.ir_module\nclass Post:\n    @A.prim_func")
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


def gmax_source(M, NB, GB, MC):
    """x [M, NB] fp16 (a core's logits / its column scales), sc [NB] f32: o [M, NB / GB] = max over each group of
    GB blocks of x * sc, per lane. MC rows at a time through L1."""
    G = NB // GB
    L = []
    w = L.append
    w("@A.ir_module\nclass Post:\n    @A.prim_func")
    w(f'    def main(x: A.Buffer(({M}, {NB}), "float16x64", scope=A.DDR)):')
    i = "        "
    w(f'{i}o = A.alloc_buffer(({M}, {G}), "float16x64", scope=A.DDR)')
    w(f'{i}sc = A.alloc_constant(SCVAL, dtype="float32x64", scope=A.DDR)')
    w(f'{i}scl = A.alloc_buffer(({NB},), "float32x64", scope=A.L1)')
    w(f"{i}axol.atomic.copy(sc, output=scl)")
    w(f'{i}s = A.alloc_buffer(({MC}, {NB}), "float16x64", scope=A.L1)')
    w(f'{i}o_l1 = A.alloc_buffer(({M}, {G}), "float16x64", scope=A.L1)')
    w(f"{i}for r in A.serial({M // MC}):")
    j = i + "    "
    w(f"{j}axol.atomic.copy(x[r * {MC}:r * {MC} + {MC}, :], output=s)")
    w(f"{j}with A.Datapath():")
    e = j + "    "
    w(f'{e}vs = A.decl_stream("float16x64")')
    w(f'{e}ss = A.decl_stream("float32x64")')
    w(f'{e}os = A.decl_stream("float16x64")')
    w(f"{e}for m, b in A.grid({MC}, {NB}):")
    w(f"{e}    with A.IFD(num=0):")
    w(f"{e}        vs.push(s[m, b])")
    w(f"{e}for m, b in A.grid({MC}, {NB}):")
    w(f"{e}    with A.IFD(num=1):")
    w(f"{e}        ss.push(scl[b])")
    w(f"{e}with A.DPU():")
    f = e + "    "
    w(f'{f}a = A.var("float18x64")')
    w(f'{f}v = A.var("float18x64")')
    w(f'{f}t = A.var("float18x64")')
    w(f"{f}for n in A.serial({MC * G}):")
    h = f + "    "
    w(f'{h}a = A.cast(vs.pop(), "float18x64")')
    w(f'{h}t = A.cast(ss.pop(), "float18x64")')
    w(f"{h}a = a * t")
    w(f"{h}for b in A.serial({GB - 1}):")
    w(f'{h}    v = A.cast(vs.pop(), "float18x64")')
    w(f'{h}    t = A.cast(ss.pop(), "float18x64")')
    w(f"{h}    v = v * t")
    w(f"{h}    a = A.max(a, v)")
    w(f'{h}os.push(A.cast(a, "float16x64"))')
    w(f"{e}for m, g in A.grid({MC}, {G}):")
    w(f"{e}    with A.ODR():")
    w(f"{e}        o_l1[r * {MC} + m, g] = os.pop()")
    w(f"{i}axol.atomic.copy(o_l1, output=o)")
    w(f"{i}A.output(o)")
    return "\n".join(L) + "\n"


def _compile(src, out_dir, consts=None, cls="Post"):
    import axelera.compiler.alto.script as A
    from axelera.compiler.alto import axol
    from axelera.compiler.alto.compiler.config.config import AltoConfig
    from axelera.compiler.alto.compiler.driver import compile as alto_compile
    from axelera.config import HardwareGeneration

    out_dir = Path(out_dir)
    out_dir.mkdir(parents=True, exist_ok=True)
    (out_dir / "module_src.py").write_text(src)
    ns = {"A": A, "axol": axol, **(consts or {})}
    exec(compile(src, str(out_dir / "module_src.py"), "exec"), ns)
    return alto_compile(ns[cls], AltoConfig(output_dir=out_dir / "build", clean_output_dir=True,
                                               generation=HardwareGeneration.OMEGA, num_cores=1,
                                               enable_llm_support=bool(consts)))


def compile_sum(M, H, cores, out_dir):
    NBt = H // 64
    return _compile(sum_source(M, NBt, NBt // cores, cores), out_dir)


def compile_gmax(M, N, GB, out_dir, MC=16):
    """N: one core's columns. Returns (axm, offset of the scales in its constant pool)."""
    import json
    import zipfile

    NB = N // 64
    assert NB % GB == 0 and M % MC == 0, (NB, GB, M, MC)
    axm = _compile(gmax_source(M, NB, GB, MC), out_dir, {"SCVAL": np.full((NB, 64), SC_MARK, np.float32)})
    z = zipfile.ZipFile(axm)
    m = json.loads(z.read("model.json"))
    const = z.read(next(p["blob_file"] for p in m["memory_pools"] if p["name"] == "ddr_constant"))
    mark = np.full((NB, 64), SC_MARK, np.float32).tobytes()
    off = const.find(mark)
    assert off == 0, f"scales at {off}, not first in the constant pool"
    return axm


def gmax_blob(s, c, cores):
    """Core c's constant pool for gmax: its columns' scales (f32)."""
    N = s.shape[0] // cores
    return np.ascontiguousarray(s[c * N:(c + 1) * N], np.float32).tobytes()


def add_barrier(src, kernel, cores):
    """The kernel's C with c2c_init + c2c_barrier(cores) at the top of the kernel function: every core's earlier call
    in the graph (its partial) is done before any core reads the partials."""
    m = re.search(r"int\s+" + re.escape(kernel) + r"\s*\(\s*uint32_t\s+\w+\s*,\s*uint64_t\s+\w+\s*\[\s*\]\s*\)\s*\{",
                  src)
    assert m, f"kernel function {kernel} not found"
    inc = "" if "#include <c2c.h>" in src else "#include <c2c.h>\n"
    body = (f"\n  if (c2c_init() != 0) {{ return -1; }}\n  {BARRIER}({cores});\n")
    return inc + src[:m.end()] + body + src[m.end():]


def _run(axm, inputs, out):
    from axelera.runtime import Context

    ctx = Context()
    conn = ctx.device_connect(None, num_sub_devices=1)
    inst = conn.load_model_instance(ctx.load_model(str(axm)), num_sub_devices=1, aipu_cores=1)
    inst.run(inputs, out if isinstance(out, list) else [out])
    return out


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("kind", choices=["sum", "gmax"])
    ap.add_argument("--rows", type=int, default=64)
    ap.add_argument("--H", type=int, default=2560)
    ap.add_argument("--cores", type=int, default=4)
    ap.add_argument("--N", type=int, default=26880, help="gmax: one core's columns")
    ap.add_argument("--gb", type=int, default=42, help="gmax: column blocks a group")
    ap.add_argument("--compile-only", action="store_true")
    a = ap.parse_args()
    M, C = a.rows, a.cores
    work = Path(tempfile.mkdtemp(prefix=f"{a.kind}-"))
    rng = np.random.default_rng(0)
    t = time.time()
    if a.kind == "sum":
        H = a.H
        axm = compile_sum(M, H, C, work)
        print(f"compile {time.time() - t:.0f}s: {axm}", flush=True)
        if a.compile_only:
            return
        x = rng.normal(0, 4, (C, M, H // 64, 64)).astype(np.float16)
        o = _run(axm, [x], np.zeros((M, H // 64 // C, 64), np.float16))
        ref = x.astype(np.float64).sum(0)[:, :H // 64 // C]
    else:
        NB = a.N // 64
        axm = compile_gmax(M, a.N, a.gb, work)
        print(f"compile {time.time() - t:.0f}s: {axm}", flush=True)
        if a.compile_only:
            return
        # the compiled placeholder scales are SC_MARK: check against that
        x = rng.normal(0, 4, (M, NB, 64)).astype(np.float16)
        o = _run(axm, [x], np.zeros((M, NB // a.gb, 64), np.float16))
        ref = (x.astype(np.float64) * SC_MARK).reshape(M, NB // a.gb, a.gb, 64).max(2)
    err = np.abs(o.astype(np.float64) - ref)
    print(f"{a.kind}: max abs err {err.max():.3e}, ref |max| {np.abs(ref).max():.2f}, "
          f"rel {err.max() / np.abs(ref).max():.2e}", flush=True)


if __name__ == "__main__":
    sys.exit(main())
