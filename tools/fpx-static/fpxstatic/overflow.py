"""Overflow rates omega (Section III-E): the fraction of finite operand tuples, drawn
uniformly over the FP32 bit patterns, whose result is infinite.

`sample(op, n, seed)` repeats the paper's experiment (N = 500,000). `closed_form(op)`
gives the rate for FADD and FMUL from the exponent fields, which the paper leaves to
future work (Section VII); it ignores ties at the rounding boundary, whose measure is
about 2^-24 of the overflowing pairs.
"""

import math

import numpy as np


def _finite_operands(rng, n, k):
    bits = rng.integers(0, 1 << 32, size=(n, k), dtype=np.uint64).astype(np.uint32)
    vals = bits.view(np.float32)
    keep = np.isfinite(vals).all(axis=1)
    return vals[keep]


def sample(op, n=500_000, seed=0):
    """(rate, overflowing, finite tuples) for op in FADD, FMUL, FFMA, MUFU.EX2."""
    rng = np.random.default_rng(seed)
    with np.errstate(over="ignore", invalid="ignore"):
        if op == "FADD":
            v = _finite_operands(rng, n, 2)
            r = v[:, 0] + v[:, 1]
        elif op == "FMUL":
            v = _finite_operands(rng, n, 2)
            r = v[:, 0] * v[:, 1]
        elif op == "FFMA":
            v = _finite_operands(rng, n, 3).astype(np.float64)
            # x*y is exact in binary64 (48 significant bits); the sum rounds once in
            # binary64 and once more to binary32, which moves only exact ties.
            r = (v[:, 0] * v[:, 1] + v[:, 2]).astype(np.float32)
        elif op == "MUFU.EX2":
            v = _finite_operands(rng, n, 1)
            r = np.exp2(v[:, 0].astype(np.float64)).astype(np.float32)
        else:
            raise ValueError(op)
    hits = int(np.isinf(r).sum())
    return hits / len(r), hits, len(r)


def closed_form(op):
    """Exact omega (up to rounding ties) for a uniform finite FP32 operand pair.

    A finite operand has its 8-bit exponent field e uniform on 0..254 (all 2^23 mantissas
    each). Overflow needs both operands normal and large, so subnormals do not matter.
    """
    n = 255.0
    if op == "FADD":
        # Same signs (1/2). Exponent fields equal at 254: 1.a + 1.b >= 2 always overflows.
        # Fields 254 and 254-k (k >= 1): 1.a + 2^-k (1.b) >= 2 has probability 1.5 * 2^-k.
        # Total over ordered pairs: 1 + 2 * sum_k 1.5 * 2^-k = 4.
        return 0.5 * 4.0 / (n * n)
    if op == "FMUL":
        # Unbiased exponents E1 + E2 >= 128 always overflows: fields e1 + e2 >= 382,
        # sum_{s=382}^{508} (509 - s) = 8128 pairs. At e1 + e2 = 381 (128 pairs) the
        # product overflows iff (1.a)(1.b) >= 2, probability 2 - 2 ln 2.
        return (8128 + 128 * (2 - 2 * math.log(2))) / (n * n)
    raise ValueError(op)


def main(argv=None):
    import argparse

    ap = argparse.ArgumentParser(description="overflow rates omega (Section III-E)")
    ap.add_argument("-n", type=int, default=500_000)
    ap.add_argument("--seed", type=int, default=0)
    args = ap.parse_args(argv)
    from .model import PAPER_OMEGA

    for op in ("FADD", "FMUL", "FFMA", "MUFU.EX2"):
        rate, hits, total = sample(op, args.n, args.seed)
        exact = closed_form(op) if op in ("FADD", "FMUL") else None
        paper = PAPER_OMEGA.get(op)
        print(f"{op:9s} sampled {rate:.6e} ({hits}/{total})"
              + (f"  closed form {exact:.6e}" if exact is not None else "")
              + (f"  paper {paper:.6e}" if paper is not None else ""))


if __name__ == "__main__":
    main()
