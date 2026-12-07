"""fpx-static: selective floating-point exception checks for NVIDIA GPUs (arXiv:2612.06994).

    python3 -m fpxstatic analyze PROG [--mode dfg] [-o flags.tsv]   # per-instruction decisions
    python3 -m fpxstatic counts PROG...                              # Table IV: checks per mode
    python3 -m fpxstatic table1                                      # Table I
    python3 -m fpxstatic overflow [-n N]                             # omega by sampling (numpy)
    python3 -m fpxstatic verify                                      # Section III-E proofs (z3)

PROG is a CUDA executable, a cubin, or a text file of `cuobjdump -sass` / `nvdisasm`
output. Executables are disassembled with $CUDA_HOME/bin/cuobjdump.
"""

import argparse
import os
import shutil
import subprocess
import sys

from . import analysis, model
from .sass import parse_sass

MODES = {"fpx": analysis.fpx, "ila": analysis.ila, "dfg": analysis.dfg}


def _cuobjdump():
    home = os.environ.get("CUDA_HOME")
    if home and os.path.exists(os.path.join(home, "bin", "cuobjdump")):
        return os.path.join(home, "bin", "cuobjdump")
    return shutil.which("cuobjdump") or "/usr/local/cuda/bin/cuobjdump"


def load(path, arch=None):
    with open(path, "rb") as fh:
        head = fh.read(4)
    if head == b"\x7fELF":
        text = subprocess.run([_cuobjdump(), "-sass", path], check=True,
                              capture_output=True, text=True).stdout
    else:
        with open(path) as fh:
            text = fh.read()
    return parse_sass(text, arch)


def _opts(a, mode):
    if mode == "fpx":
        return {}
    return {"tau_nan": a.tau_nan, "tau_inf": a.tau_inf, "mufu_ftz": a.mufu_ftz}


def cmd_analyze(a):
    funcs = load(a.prog, a.arch)
    if a.kernel:
        funcs = [f for f in funcs if a.kernel in f.name]
    dec = MODES[a.mode](funcs, **_opts(a, a.mode))
    out = open(a.output, "w") if a.output else sys.stdout
    analysis.write_flags(dec, out, a.mode)
    if a.output:
        out.close()
    c = analysis.counts(dec)
    print(f"{a.mode}: {c['instrs']} FP32 instructions, checks NaN {c['NaN']} INF {c['INF']} "
          f"DIV0 {c['DIV0']}; FP64 instructions {c['FP64']}", file=sys.stderr)


def cmd_counts(a):
    print(f"{'program':24s} {'NaN fpx/ila/dfg':>18s} {'INF fpx/ila/dfg':>18s} {'DIV0 fpx/ila/dfg':>18s}")
    for prog in a.progs:
        funcs = load(prog, a.arch)
        cs = [analysis.counts(MODES[m](funcs, **_opts(a, m))) for m in ("fpx", "ila", "dfg")]
        name = os.path.basename(prog)
        print(f"{name:24s} " + " ".join(f"{'/'.join(str(c[k]) for c in cs):>18s}"
                                        for k in ("NaN", "INF", "DIV0")))


def cmd_table1(a):
    b = model.D_BASE
    rows = [("FADD", model.fadd(b, b)), ("FMUL", model.fmul(b, b)), ("FFMA", model.ffma(b, b, b)),
            ("MUFU.RCP", model.mufu("RCP", b)), ("MUFU.RSQ", model.mufu("RSQ", b))]
    print(f"{'instr':9s} {'P(+NaN)':>12s} {'P(-NaN)':>12s} {'P(NaN)':>12s} {'P(+inf)':>12s} "
          f"{'P(-inf)':>12s} {'P(inf)':>12s}")
    for n, d in rows:
        print(f"{n:9s} {d.nan / 2:12.6e} {d.nan / 2:12.6e} {d.nan:12.6e} {d.pinf:12.6e} "
              f"{d.ninf:12.6e} {d.inf:12.6e}")


def main(argv=None):
    ap = argparse.ArgumentParser(prog="fpxstatic", description=__doc__,
                                 formatter_class=argparse.RawDescriptionHelpFormatter)
    sub = ap.add_subparsers(dest="cmd", required=True)
    p = sub.add_parser("analyze")
    p.add_argument("prog")
    p.add_argument("--mode", choices=sorted(MODES), default="dfg")
    p.add_argument("-o", "--output")
    p.add_argument("--kernel", help="only functions whose name contains this")
    p.add_argument("--arch", help="cubin architecture to read, e.g. sm_120")
    p.add_argument("--tau-nan", type=float, default=analysis.TAU_NAN)
    p.add_argument("--tau-inf", type=float, default=analysis.TAU_INF)
    p.add_argument("--mufu-ftz", action="store_true",
                   help="model MUFU's flush of subnormal operands to zero (not in the paper)")
    p.set_defaults(fn=cmd_analyze)
    p = sub.add_parser("counts")
    p.add_argument("progs", nargs="+")
    p.add_argument("--arch")
    p.add_argument("--tau-nan", type=float, default=analysis.TAU_NAN)
    p.add_argument("--tau-inf", type=float, default=analysis.TAU_INF)
    p.add_argument("--mufu-ftz", action="store_true",
                   help="model MUFU's flush of subnormal operands to zero (not in the paper)")
    p.set_defaults(fn=cmd_counts)
    p = sub.add_parser("table1")
    p.set_defaults(fn=cmd_table1)
    p = sub.add_parser("overflow")
    p.add_argument("-n", type=int, default=500_000)
    p.add_argument("--seed", type=int, default=0)
    p.set_defaults(fn=lambda a: __import__("fpxstatic.overflow", fromlist=["main"]).main(
        ["-n", str(a.n), "--seed", str(a.seed)]))
    p = sub.add_parser("verify")
    p.set_defaults(fn=lambda a: sys.exit(1 if __import__("fpxstatic.verify_z3", fromlist=["main"]).main() > 2 else 0))
    a = ap.parse_args(argv)
    a.fn(a)


if __name__ == "__main__":
    main()
