"""Table V from bench/run.py's reports: FP32 exceptions found under all checks (FPX), ILA's
and DFG's, counted as GPU-FPX and the paper count them, per source location and kind, and
also per instruction.

    python3 tools/fpx-static/bench/coverage.py [PROG...]

Coverage: of the source lines where FPX finds an exception (any kind), the share where the
mode finds one too. A miss can still be caught downstream, where the value flows into a
checked instruction; the per-kind columns show that case as a shift between kinds or lines.
"""

import os
import sys

HERE = os.path.dirname(os.path.abspath(__file__))
ROOT = os.path.abspath(os.path.join(HERE, "..", "..", ".."))
sys.path.insert(0, os.path.join(HERE, ".."))

from fpxstatic.lines import line_table  # noqa: E402

OUT = os.environ.get("FPX_OUT", os.path.join(ROOT, "build", "fpx", "out"))
RUN = os.path.join(ROOT, "build", "fpx", "run")
KINDS = ("NaN", "INF", "SUB", "DIV0")
MODES = ("fpx", "ila", "dfg")


def sites(prog, mode):
    path = os.path.join(RUN, f"{prog}.{mode}.report")
    if not os.path.exists(path):
        return None
    out = set()
    with open(path) as fh:
        for line in fh:
            if line.startswith("#"):
                continue
            kind, prec, func, off = line.split("\t")[:4]
            if prec == "FP32":
                out.add((kind, func, int(off, 16)))
    return out


def main(argv):
    progs = argv or sorted({f.split(".")[0] for f in os.listdir(RUN) if f.endswith(".fpx.report")})
    print(f"{'program':10s} " + " ".join(f"{k + ' fpx/ila/dfg':>16s}" for k in KINDS)
          + f" {'lines covered ila/dfg':>22s} {'instrs covered ila/dfg':>23s}")
    for prog in progs:
        s = {m: sites(prog, m) for m in MODES}
        if any(v is None for v in s.values()):
            continue
        lines = line_table(os.path.join(OUT, prog))

        def loc(func, off):
            return lines.get((func, off), f"{func}+{off:#x}")

        by_line = {m: {(k, loc(f, o)) for k, f, o in s[m]} for m in MODES}
        cols = []
        for k in KINDS:
            cols.append("/".join(str(sum(1 for kk, _ in by_line[m] if kk == k)) for m in MODES))
        fl = {l for _, l in by_line["fpx"]}
        fi = {(f, o) for _, f, o in s["fpx"]}
        cov = []
        for m in ("ila", "dfg"):
            ml = {l for _, l in by_line[m]}
            mi = {(f, o) for _, f, o in s[m]}
            cov.append((len(fl & ml), len(fi & mi)))
        lc = "/".join(f"{a}" for a, _ in cov) + f" of {len(fl)}"
        ic = "/".join(f"{b}" for _, b in cov) + f" of {len(fi)}"
        print(f"{prog:10s} " + " ".join(f"{c:>16s}" for c in cols) + f" {lc:>22s} {ic:>23s}")


if __name__ == "__main__":
    main(sys.argv[1:])
