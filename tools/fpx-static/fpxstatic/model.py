"""Exception-probability model of arXiv:2612.06994 (Gul, Pai), Sections III and V-F.

A value's risk is a `Dist`: the probability that it is NaN, +inf, -inf, +0, -0, or a
negative finite nonzero number. The paper's 4-tuple (alpha, beta+, beta-, gamma0) is
(nan, pinf, ninf, pzero + nzero); the zero signs and `neg` are kept apart because
MUFU.RSQ and MUFU.LG2 need them (eqs. 17-19). The rest of the mass is positive finite
nonzero.

`phi(op, operands)` is the paper's Phi: it substitutes operand distributions into the
formulas and returns the result's distribution. Formula numbers refer to the paper.
"""

from dataclasses import dataclass
import math

TWO32 = float(1 << 32)


@dataclass(frozen=True)
class Dist:
    nan: float = 0.0
    pinf: float = 0.0
    ninf: float = 0.0
    pzero: float = 0.0
    nzero: float = 0.0
    neg: float = 0.0  # negative, finite, nonzero
    # Subnormal parts of the positive and negative finite mass. Only the MUFU flush-to-zero
    # extension (mufu(..., ftz=True)) reads them; the paper's formulas do not.
    psub: float = 0.0
    nsub: float = 0.0

    @property
    def zero(self):  # gamma0
        return self.pzero + self.nzero

    @property
    def inf(self):
        return self.pinf + self.ninf

    @property
    def finite_nonzero(self):  # f_X of eq. (7)
        return max(0.0, 1.0 - self.nan - self.pinf - self.ninf - self.zero)

    @property
    def pos(self):  # positive, finite, nonzero
        return max(0.0, self.finite_nonzero - self.neg)

    def tuple4(self):
        return (self.nan, self.pinf, self.ninf, self.zero)

    def negated(self):
        return Dist(self.nan, self.ninf, self.pinf, self.nzero, self.pzero, self.pos,
                    self.nsub, self.psub)

    def absolute(self):
        return Dist(self.nan, self.pinf + self.ninf, 0.0, self.pzero + self.nzero, 0.0, 0.0,
                    self.psub + self.nsub, 0.0)

    def is_safe(self):
        return self.nan == 0 and self.pinf == 0 and self.ninf == 0


# Uniform over the 2^32 FP32 bit patterns (the paper's D_base, eq. 20, before rounding).
D_BASE = Dist(
    nan=((1 << 24) - 2) / TWO32,
    pinf=1 / TWO32,
    ninf=1 / TWO32,
    pzero=1 / TWO32,
    nzero=1 / TWO32,
    neg=(255 * (1 << 23) - 1) / TWO32,
    psub=((1 << 23) - 1) / TWO32,
    nsub=((1 << 23) - 1) / TWO32,
)
# Of the finite nonzero bit patterns of one sign, the subnormal ones.
SUB_OF_FINITE = ((1 << 23) - 1) / (255 * (1 << 23) - 1)
# Proven finite and non-NaN (eq. 21). The paper's tuple has no sign information, so
# MUFU.RSQ of a safe operand is not NaN: `neg` stays 0 as in the paper's all-safe rule.
D_SAFE = Dist()


def from_literal(value):
    """Distribution of a known constant (an immediate operand)."""
    if math.isnan(value):
        return Dist(nan=1.0)
    if math.isinf(value):
        return Dist(pinf=1.0) if value > 0 else Dist(ninf=1.0)
    return D_SAFE


# Overflow rates omega: the probability that finite operands drawn uniformly over the bit
# patterns give an infinite result (Section III-E). These are the paper's sampled values
# (Table I); `overflow.py` re-samples them and gives closed forms for FADD and FMUL.
PAPER_OMEGA = {
    "FADD": 4.04e-05,  # Table II; Table I adds the beta terms on top
    "FMUL": 1.260972e-01,
    "FFMA": 1.256112e-01,
}
OMEGA = dict(PAPER_OMEGA)
# MUFU operations with a finite-input overflow (not in the paper's tables). EX2 of x >= 128
# overflows: of the positive finite bit patterns, those with exponent field >= 134.
EX2_OVERFLOW_OF_POSITIVE = 121 / 255
OMEGA["MUFU.EX2"] = 0.5 * EX2_OVERFLOW_OF_POSITIVE


def _clip(d):
    def c(x):
        return min(1.0, max(0.0, x))

    nan, pinf, ninf = c(d.nan), c(d.pinf), c(d.ninf)
    pz, nz = c(d.pzero), c(d.nzero)
    neg = c(min(d.neg, 1.0 - nan - pinf - ninf - pz - nz))
    return Dist(nan, pinf, ninf, pz, nz, max(0.0, neg), c(d.psub), c(d.nsub))


def _result(nan, pinf, ninf):
    """An FP result: the paper's (P_NaN, P+INF, P-INF, 0); the finite rest is split evenly
    between signs (the same assumption eq. 7 makes for f_X)."""
    rest = max(0.0, 1.0 - nan - pinf - ninf)
    sub = rest / 2 * SUB_OF_FINITE  # uniform-bits share, for the FTZ extension
    return _clip(Dist(nan, pinf, ninf, 0.0, 0.0, rest / 2, sub, sub))


def fadd(x, y, omega=None):
    w = OMEGA["FADD"] if omega is None else omega
    nan = x.nan + y.nan - x.nan * y.nan + x.ninf * y.pinf + x.pinf * y.ninf  # (1), (23)
    pinf = x.pinf * (1 - y.nan - y.ninf) + y.pinf * (1 - x.nan - x.ninf) - x.pinf * y.pinf  # (2)
    ninf = x.ninf * (1 - y.nan - y.pinf) + y.ninf * (1 - x.nan - x.pinf) - x.ninf * y.ninf  # (3)
    return _result(nan, pinf + w / 2, ninf + w / 2)  # (24), (25)


def _fmul_terms(x, y):
    e0inf = x.zero * (y.ninf + y.pinf) + y.zero * (x.ninf + x.pinf)  # (5)
    fx, fy = x.finite_nonzero, y.finite_nonzero
    cross = fy / 2 * (x.pinf + x.ninf) + fx / 2 * (y.pinf + y.ninf)
    gp = x.pinf * y.pinf + x.ninf * y.ninf + cross  # (7)
    gn = x.pinf * y.ninf + x.ninf * y.pinf + cross  # (8)
    return e0inf, gp, gn


def fmul(x, y, omega=None):
    w = OMEGA["FMUL"] if omega is None else omega
    e0inf, gp, gn = _fmul_terms(x, y)
    nan = x.nan + y.nan - x.nan * y.nan + e0inf  # (6), (26)
    return _result(nan, gp + w / 2, gn + w / 2)  # (9), (27), (28)


def ffma(x, y, z, omega=None):
    """Z = x * y + z (the paper's W is `z`)."""
    w = OMEGA["FFMA"] if omega is None else omega
    e0inf, gp, gn = _fmul_terms(x, y)
    a = (x.nan, y.nan, z.nan)
    nan = (a[0] + a[1] + a[2] - a[0] * a[1] - a[1] * a[2] - a[0] * a[2] + a[0] * a[1] * a[2]
           + e0inf + gp * z.ninf + gn * z.pinf)  # (11), (29)
    ap = x.nan + y.nan - x.nan * y.nan + e0inf
    pinf = gp * (1 - z.nan - z.ninf) + z.pinf * (1 - ap - gn) - gp * z.pinf  # (12), (30)
    ninf = gn * (1 - z.nan - z.pinf) + z.ninf * (1 - ap - gp) - gn * z.ninf  # (13), (31)
    return _result(nan, pinf + w / 2, ninf + w / 2)


def mufu(fn, x, ftz=False):
    """MUFU.<fn> of x. RCP and RSQ are eqs. (15)-(19); the others follow the same
    case analysis (IEEE 754 special values of the function).

    ftz: the hardware flushes a subnormal operand to a zero of the same sign first
    (measured on sm_120 by tests/fpx-static/mufu_subnormal.cu), so it counts as that zero.
    The paper's model leaves this out (Section VII); it is the cause of its missed
    MUFU.RSQ infinity in histo."""
    if ftz:
        x = Dist(x.nan, x.pinf, x.ninf, x.pzero + x.psub, x.nzero + x.nsub,
                 max(0.0, x.neg - x.nsub), 0.0, 0.0)
    if fn == "RCP":  # 1/x
        return _result(x.nan, x.pzero, x.nzero)  # (15), (16)
    if fn == "RSQ":  # 1/sqrt(x)
        return _result(x.nan + x.ninf + x.neg, x.pzero, x.nzero)  # (17)-(19)
    if fn == "SQRT":
        return _result(x.nan + x.ninf + x.neg, x.pinf, 0.0)
    if fn == "LG2":  # log2(+-0) = -inf, log2(x<0) = NaN
        return _result(x.nan + x.ninf + x.neg, x.pinf, x.zero)
    if fn == "EX2":  # 2^x: +inf for x = +inf or x >= 128
        return _result(x.nan, x.pinf + EX2_OVERFLOW_OF_POSITIVE * x.pos, 0.0)
    if fn in ("SIN", "COS"):
        return _result(x.nan + x.pinf + x.ninf, 0.0, 0.0)
    if fn == "TANH":
        return _result(x.nan, 0.0, 0.0)
    return _result(x.nan, x.pinf, x.ninf)  # unknown function: NaN and inf propagate


def saturated():
    """.SAT clamps to [0, 1] and turns NaN into +0: no NaN or inf can come out."""
    return _result(0.0, 0.0, 0.0)


def all_safe_result(op):
    """Rule (34)-(36): every operand safe, so P_NaN = 0 and P_INF = omega."""
    w = OMEGA.get(op, 0.0)
    return _result(0.0, w / 2, w / 2)
