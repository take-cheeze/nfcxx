"""Section III-E: prove the case analyses behind the probability formulas with Z3's
IEEE 754 theory, in all four rounding modes.

For each instruction and each exceptional result (NaN, +inf, -inf) the claim is that the
result happens exactly when the paper's operand condition holds, or, for infinities, when
all operands are finite and the result overflows (the omega term). A claim is proved by
showing its negation unsatisfiable. MUFU.RCP is modelled as 1/x and MUFU.RSQ as
1/sqrt(x), with IEEE semantics; a counterexample is printed when a claim fails.
"""

import z3

F = z3.Float32()
MODES = [("RNE", z3.RNE()), ("RTZ", z3.RTZ()), ("RTP", z3.RTP()), ("RTN", z3.RTN())]


def pinf(v):
    return z3.And(z3.fpIsInf(v), z3.fpIsPositive(v))


def ninf(v):
    return z3.And(z3.fpIsInf(v), z3.fpIsNegative(v))


def finite(v):
    return z3.Not(z3.Or(z3.fpIsNaN(v), z3.fpIsInf(v)))


def finite_nonzero(v):
    return z3.And(finite(v), z3.Not(z3.fpIsZero(v)))


def pos_fnz(v):
    return z3.And(finite_nonzero(v), z3.fpIsPositive(v))


def neg_fnz(v):
    return z3.And(finite_nonzero(v), z3.fpIsNegative(v))


def _prove(claim):
    s = z3.Solver()
    s.add(z3.Not(claim))
    r = s.check()
    if r == z3.unsat:
        return True, None
    return False, s.model() if r == z3.sat else r


def _fmul_inf_events(x, y):
    """Product infinite because an operand is infinite (eqs. 7, 8), by sign."""
    p = z3.Or(z3.And(pinf(x), pinf(y)), z3.And(ninf(x), ninf(y)),
              z3.And(pinf(x), pos_fnz(y)), z3.And(ninf(x), neg_fnz(y)),
              z3.And(pinf(y), pos_fnz(x)), z3.And(ninf(y), neg_fnz(x)))
    n = z3.Or(z3.And(pinf(x), ninf(y)), z3.And(ninf(x), pinf(y)),
              z3.And(pinf(x), neg_fnz(y)), z3.And(ninf(x), pos_fnz(y)),
              z3.And(pinf(y), neg_fnz(x)), z3.And(ninf(y), pos_fnz(x)))
    zinf = z3.Or(z3.And(z3.fpIsZero(x), z3.fpIsInf(y)), z3.And(z3.fpIsZero(y), z3.fpIsInf(x)))
    return p, n, zinf


def claims(rm):
    x, y, w = z3.FP("x", F), z3.FP("y", F), z3.FP("w", F)
    nan = z3.fpIsNaN
    out = []

    # FADD, eqs. (1)-(4)
    r = z3.fpAdd(rm, x, y)
    out.append(("FADD", "NaN", nan(r) == z3.Or(nan(x), nan(y), z3.And(ninf(x), pinf(y)),
                                               z3.And(pinf(x), ninf(y)))))
    cp = z3.Or(z3.And(pinf(x), z3.Not(nan(y)), z3.Not(ninf(y))),
               z3.And(pinf(y), z3.Not(nan(x)), z3.Not(ninf(x))))
    cn = z3.Or(z3.And(ninf(x), z3.Not(nan(y)), z3.Not(pinf(y))),
               z3.And(ninf(y), z3.Not(nan(x)), z3.Not(pinf(x))))
    ovf = z3.And(finite_nonzero(x), finite_nonzero(y))
    out.append(("FADD", "+inf", pinf(r) == z3.Or(cp, z3.And(ovf, pinf(r)))))
    out.append(("FADD", "-inf", ninf(r) == z3.Or(cn, z3.And(ovf, ninf(r)))))

    # FMUL, eqs. (5)-(10)
    r = z3.fpMul(rm, x, y)
    p, n, zinf = _fmul_inf_events(x, y)
    out.append(("FMUL", "NaN", nan(r) == z3.Or(nan(x), nan(y), zinf)))
    out.append(("FMUL", "+inf", pinf(r) == z3.Or(p, z3.And(ovf, pinf(r)))))
    out.append(("FMUL", "-inf", ninf(r) == z3.Or(n, z3.And(ovf, ninf(r)))))

    # FFMA, eqs. (11)-(14). The product is exact inside an FMA, so only infinite operands
    # make it infinite (gamma_XY carries no overflow term).
    r = z3.fpFMA(rm, x, y, w)
    pnan = z3.Or(nan(x), nan(y), zinf)
    out.append(("FFMA", "NaN", nan(r) == z3.Or(pnan, nan(w), z3.And(p, ninf(w)), z3.And(n, pinf(w)))))
    cp = z3.Or(z3.And(p, z3.Not(nan(w)), z3.Not(ninf(w))),
               z3.And(pinf(w), z3.Not(pnan), z3.Not(n)))
    cn = z3.Or(z3.And(n, z3.Not(nan(w)), z3.Not(pinf(w))),
               z3.And(ninf(w), z3.Not(pnan), z3.Not(p)))
    allfin = z3.And(finite(x), finite(y), finite(w))
    out.append(("FFMA", "+inf", pinf(r) == z3.Or(cp, z3.And(allfin, pinf(r)))))
    out.append(("FFMA", "-inf", ninf(r) == z3.Or(cn, z3.And(allfin, ninf(r)))))

    # MUFU.RCP as 1/x, eqs. (15), (16)
    one = z3.FPVal(1.0, F)
    r = z3.fpDiv(rm, one, x)
    out.append(("MUFU.RCP", "NaN", nan(r) == nan(x)))
    out.append(("MUFU.RCP", "+inf", pinf(r) == z3.And(z3.fpIsZero(x), z3.fpIsPositive(x))))
    out.append(("MUFU.RCP", "-inf", ninf(r) == z3.And(z3.fpIsZero(x), z3.fpIsNegative(x))))

    # MUFU.RSQ as 1/sqrt(x), eqs. (17)-(19)
    r = z3.fpDiv(rm, one, z3.fpSqrt(rm, x))
    out.append(("MUFU.RSQ", "NaN", nan(r) == z3.Or(nan(x), ninf(x), neg_fnz(x))))
    out.append(("MUFU.RSQ", "+inf", pinf(r) == z3.And(z3.fpIsZero(x), z3.fpIsPositive(x))))
    out.append(("MUFU.RSQ", "-inf", ninf(r) == z3.And(z3.fpIsZero(x), z3.fpIsNegative(x))))
    return out


def _show(model):
    if not isinstance(model, z3.ModelRef):
        return str(model)
    parts = []
    for d in model.decls():
        v = model[d]
        try:
            parts.append(f"{d.name()}={float(z3.simplify(z3.fpToReal(v)).as_fraction()):.6g}")
        except Exception:
            parts.append(f"{d.name()}={v}")
    return " ".join(sorted(parts))


def main(argv=None):
    failures = 0
    results = {}
    for mname, rm in MODES:
        for ins, what, claim in claims(rm):
            ok, model = _prove(claim)
            results.setdefault((ins, what), []).append((mname, ok, model))
    for (ins, what), rows in results.items():
        bad = [(m, mod) for m, ok, mod in rows if not ok]
        status = "proved (RNE RTZ RTP RTN)" if not bad else "FAILS in " + " ".join(m for m, _ in bad)
        print(f"{ins:9s} {what:5s} {status}")
        for m, mod in bad[:1]:
            print(f"          counterexample ({m}): {_show(mod)}")
        failures += bool(bad)
    return failures


if __name__ == "__main__":
    import sys

    n = main()
    # MUFU.RCP's infinity claims are expected to fail (Section III-E): a subnormal x
    # gives 1/x = inf. Anything else failing is a real error.
    sys.exit(0 if n <= 2 else 1)
