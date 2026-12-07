"""Regression for tools/fpx-static (arXiv:2612.06994), docs/notes/fpx-static.md.

Checks, without a GPU:
  1. Table I from the formulas and D_base (the paper's printed digits).
  2. The formulas against exact enumeration: operands drawn from random distributions over
     NaN, +-inf, +-0 and small finite values, the operation done in float32 (numpy if
     present, else Python floats, exact for these values).
  3. Fig. 2 / Table II: the DFG state on the four-instruction example.
  4. SASS parsing and the ILA/DFG/FPX decisions on hand-written SASS (operand modifiers,
     immediates, .SAT, predication, block boundaries, MUFU, FP64).
"""

import itertools
import math
import os
import random
import sys

sys.path.insert(0, os.path.join(os.path.dirname(__file__), "..", "..", "tools", "fpx-static"))

from fpxstatic import analysis, model  # noqa: E402
from fpxstatic.model import D_BASE, D_SAFE, Dist  # noqa: E402
from fpxstatic.sass import basic_blocks, parse_sass  # noqa: E402

failures = 0


def check(cond, what):
    global failures
    if not cond:
        failures += 1
        print("FAIL:", what)


def close(a, b, rel=1e-6, abs_=1e-15):
    return abs(a - b) <= max(abs_, rel * max(abs(a), abs(b)))


# 1. Table I ----------------------------------------------------------------------------
b = D_BASE
table1 = {  # (P(NaN total), P(+inf), P(inf total)) as printed, 7 significant digits
    "FADD": (fadd := model.fadd(b, b), 7.797240e-03, 2.020046e-05, 4.040092e-05),
    "FMUL": (model.fmul(b, b), 7.797240e-03, 6.304860e-02, 1.260972e-01),
    "FFMA": (model.ffma(b, b, b), 1.167303e-02, 6.280560e-02, 1.256112e-01),
}
for name, (d, pnan, ppinf, pinf) in table1.items():
    check(close(d.nan, pnan, 5e-7), f"Table I {name} NaN {d.nan:.6e} != {pnan:.6e}")
    check(close(d.pinf, ppinf, 5e-7), f"Table I {name} +inf {d.pinf:.6e} != {ppinf:.6e}")
    check(close(d.inf, pinf, 5e-7), f"Table I {name} inf {d.inf:.6e} != {pinf:.6e}")
check(close(model.mufu("RSQ", b).nan, 5.020e-01, 1e-3), "MUFU.RSQ NaN ~ 5.020e-1 (Section VI)")
check(close(model.mufu("RCP", b).nan, 3.906e-03, 1e-3), "MUFU.RCP NaN ~ 3.9e-3 (Section VI)")
check(close(model.mufu("RCP", b).inf, 4.66e-10, 1e-2), "MUFU.RCP inf ~ 4.7e-10 (Section VI)")

# 2. Formulas against enumeration ---------------------------------------------------------
try:
    import numpy as np

    np.seterr(all="ignore")
    f32 = np.float32

    def op_add(x, y):
        return float(f32(x) + f32(y))

    def op_mul(x, y):
        return float(f32(x) * f32(y))

    def op_fma(x, y, w):
        return float(f32(float(x) * float(y) + float(w)))

except ImportError:  # the values below are exact in binary64 too
    def op_add(x, y):
        return x + y if not (math.isinf(x) and math.isinf(y) and x != y) else math.nan

    def op_mul(x, y):
        if (x == 0 and math.isinf(y)) or (y == 0 and math.isinf(x)):
            return math.nan
        return x * y

    def op_fma(x, y, w):
        p = op_mul(x, y)
        return op_add(p, w)

INF = math.inf
# Finite nonzero values: 1.5 and -2.25 with equal mass (the even split eq. 7 assumes).
CLASSES = [math.nan, INF, -INF, 0.0, -0.0, 1.5, -2.25]


def rand_dist(rng):
    w = [rng.random() ** 3 for _ in range(5)]
    fin = rng.random()
    w += [fin, fin]
    s = sum(w)
    p = [x / s for x in w]
    return p, Dist(nan=p[0], pinf=p[1], ninf=p[2], pzero=p[3], nzero=p[4], neg=p[6])


def exact(fn, dists):
    out = {"nan": 0.0, "pinf": 0.0, "ninf": 0.0}
    for combo in itertools.product(range(len(CLASSES)), repeat=len(dists)):
        pr = 1.0
        for i, d in zip(combo, dists):
            pr *= d[i]
        if pr == 0:
            continue
        r = fn(*[CLASSES[i] for i in combo])
        if math.isnan(r):
            out["nan"] += pr
        elif r == INF:
            out["pinf"] += pr
        elif r == -INF:
            out["ninf"] += pr
    return out


def rcp(x):
    if math.isnan(x):
        return math.nan
    if x == 0:
        return math.copysign(INF, x)
    return 1.0 / x


def rsq(x):
    if math.isnan(x) or x < 0:
        return math.nan
    if x == 0:
        return math.copysign(INF, x)
    return 1.0 / math.sqrt(x)


rng = random.Random(20261204)
for trial in range(200):
    (px, dx), (py, dy), (pw, dw) = rand_dist(rng), rand_dist(rng), rand_dist(rng)
    for name, fn, ps, got in (
        ("FADD", op_add, (px, py), model.fadd(dx, dy, omega=0)),
        ("FMUL", op_mul, (px, py), model.fmul(dx, dy, omega=0)),
        ("FFMA", op_fma, (px, py, pw), model.ffma(dx, dy, dw, omega=0)),
        ("MUFU.RCP", rcp, (px,), model.mufu("RCP", dx)),
        ("MUFU.RSQ", rsq, (px,), model.mufu("RSQ", dx)),
    ):
        want = exact(fn, ps)
        if name == "FFMA":
            # Eq. (11)/(29) adds P(E_0inf) to the inclusion-exclusion over the three NaN
            # operands without removing its overlap with W = NaN, so it counts that case
            # twice: the paper's FFMA P_NaN is the exact value plus P(E_0inf) * alpha_W
            # (conservative, and at most 4.66e-10 * 3.9e-3 for D_base operands).
            e0inf = dx.zero * (dy.pinf + dy.ninf) + dy.zero * (dx.pinf + dx.ninf)
            want = dict(want, nan=want["nan"] + e0inf * dw.nan)
        for k in ("nan", "pinf", "ninf"):
            check(close(getattr(got, k), want[k], 1e-9, 1e-12),
                  f"{name} trial {trial} {k}: formula {getattr(got, k)!r} exact {want[k]!r}")

# 3. Fig. 2 / Table II -------------------------------------------------------------------
FIG2 = """
        Function : fig2
        /*0000*/                   MOV32I R2, 1.5 ;
        /*0010*/                   FADD R3, R2, RZ ;
        /*0020*/                   FMUL R4, R3, R3 ;
        /*0030*/                   EXIT ;
"""
dec = {d.offset: d for d in analysis.dfg(parse_sass(FIG2))}
fadd_d = dec[0x10]
check(fadd_d.p_nan == 0 and close(fadd_d.p_inf, 4.04e-5), f"Table II FADD tau {fadd_d.p_nan}, {fadd_d.p_inf}")
check(fadd_d.mask == 0, "Fig. 2 FADD: all-safe rule, no check")
tau_fadd = model.all_safe_result("FADD")
check(close(tau_fadd.pinf, 2.02e-5) and close(tau_fadd.ninf, 2.02e-5), "Table II tau[FADD] = (0, 2.02e-5, 2.02e-5, 0)")
want = model.fmul(tau_fadd, tau_fadd)
check(close(dec[0x20].p_nan, want.nan) and close(dec[0x20].p_inf, want.inf),
      "Table II tau[FMUL] = Phi(FMUL, tau[FADD])")
check(dec[0x20].mask == analysis.INF, "Fig. 2 FMUL: INF check only (omega_FMUL above tau_INF)")

# 4. Parsing and decisions -------------------------------------------------------------
SASS = """
        Function : k
        /*0000*/                   S2R R0, SR_TID.X ;
        /*0010*/                   LDG.E R1, desc[UR4][R2.64] ;
        /*0020*/                   LDG.E R5, desc[UR4][R2.64+0x4] ;
        /*0030*/                   FADD R6, R1, R5 ;
        /*0040*/                   FMUL R7, R1, 0.5 ;
        /*0050*/                   FFMA.SAT R8, R1, R5, R6 ;
        /*0060*/                   FADD R9, |R1|, -|R5| ;
        /*0070*/                   MUFU.RSQ R10, R6 ;
        /*0080*/                   MUFU.RCP R11, R1 ;
        /*0090*/                   FMNMX R12, R1, R5, !PT ;
        /*00a0*/                   FSETP.GT.AND P0, PT, R1, R5, PT ;
        /*00b0*/                   DADD R14, R12, R16 ;
        /*00c0*/               @P0 BRA 0xf0 ;
        /*00d0*/                   MOV R20, 0x3fc00000 ;
        /*00e0*/                   FMUL R21, R20, R20 ;
        /*00f0*/                   FMUL R22, R6, R20 ;
        /*0100*/                   MOV R23, 0x7f800000 ;
        /*0110*/                   FMUL R24, R23, 2 ;
        /*0120*/                   EXIT ;
        /*0130*/                   BRA 0x130;
        /*0140*/                   NOP;
"""
funcs = parse_sass(SASS)
check(len(funcs) == 1 and len(funcs[0].instrs) == 19, f"parse: {len(funcs[0].instrs)} instructions")
blocks = basic_blocks(funcs[0])
check([blk[0].offset for blk in blocks] == [0, 0xd0, 0xf0], f"blocks {[hex(blk[0].offset) for blk in blocks]}")
ila = {d.offset: d for d in analysis.ila(funcs)}
dfg = {d.offset: d for d in analysis.dfg(funcs)}
fpx = {d.offset: d for d in analysis.fpx(funcs)}
check(sorted(fpx) == [0x30, 0x40, 0x50, 0x60, 0x70, 0x80, 0x90, 0xb0, 0xe0, 0xf0, 0x110],
      f"fpx instruments {[hex(o) for o in sorted(fpx)]}")
check(fpx[0x70].mask == 7 and fpx[0x30].mask == 3, "fpx: every check, DIV0 on MUFU.RCP/RSQ")
NAN, INFF, DIV0 = analysis.NAN, analysis.INF, analysis.DIV0
check(ila[0x30].mask == NAN, "ila FADD: NaN only")
check(ila[0x40].mask == INFF, "ila FMUL by immediate: alpha 3.9e-3 < tau_NaN, INF from omega")
check(ila[0x50].mask == 0, "ila FFMA.SAT: no NaN or inf can come out")
check(ila[0x70].mask == NAN | DIV0 and ila[0x80].mask == DIV0, "ila MUFU.RSQ (1,0,1), MUFU.RCP (0,0,1)")
check(ila[0x90].mask == 0 and ila[0xb0].mask == 7 - DIV0, "ila skips FMNMX, keeps FP64")
check(close(ila[0x60].p_nan, 2 * D_BASE.nan - D_BASE.nan ** 2), "|x| + -|y|: no inf cancellation term")
check(dfg[0x30].mask == NAN and dfg[0x70].mask == NAN | DIV0, "dfg FADD of loads, MUFU.RSQ of it")
check(close(dfg[0x70].p_nan, model.mufu("RSQ", model.fadd(D_BASE, D_BASE)).nan), "dfg RSQ uses tau[FADD]")
check(dfg[0xe0].p_nan == 0 and dfg[0xe0].mask == INFF, "dfg MOV literal squared: all-safe rule")
check(close(dfg[0xf0].p_nan, 2 * D_BASE.nan - D_BASE.nan ** 2) and dfg[0xf0].mask == NAN | INFF,
      "dfg block start resets state: R6 and R20 are live-in, D_base")
check(close(dfg[0x110].p_nan, D_BASE.nan) and dfg[0x110].mask == INFF,
      "dfg MOV of +inf bits is not a safe literal: D_base")

print(f"fpx-static check: {'ok' if not failures else str(failures) + ' failures'}")
sys.exit(1 if failures else 0)
