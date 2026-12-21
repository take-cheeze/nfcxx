"""Solver-independent symbolic expression AST for Path B proof verification."""

from __future__ import annotations

from dataclasses import dataclass


class SVal:
    """Base class for symbolic values."""


@dataclass(frozen=True)
class SBoolVal(SVal):
    value: bool


@dataclass(frozen=True)
class SBVVal(SVal):
    value: int
    width: int


@dataclass(frozen=True)
class SFPVal(SVal):
    value: float
    width: int


@dataclass(frozen=True)
class SVar(SVal):
    name: str
    kind: str  # "int", "bool", "fp", "ptr"
    width: int = 64
    signed: bool = True


@dataclass(frozen=True)
class SUnOp(SVal):
    op: str  # neg, not, bnot, sext, zext, trunc, to_bool, from_bool, fp_neg, fp_isnan, fp_isinf, fp_isfinite
    operand: SVal
    width: int = 0
    signed: bool = True


@dataclass(frozen=True)
class SBinOp(SVal):
    op: str
    lhs: SVal
    rhs: SVal
    width: int = 0
    signed: bool = True


@dataclass(frozen=True)
class SIte(SVal):
    cond: SVal
    then_v: SVal
    else_v: SVal


@dataclass(frozen=True)
class SArrayVar(SVal):
    name: str
    elem_width: int = 32


@dataclass(frozen=True)
class SArrayStore(SVal):
    arr: SVal
    idx: SVal
    val: SVal


@dataclass(frozen=True)
class SArraySelect(SVal):
    arr: SVal
    idx: SVal


@dataclass(frozen=True)
class SArrayRangeHavoc(SVal):
    old_arr: SVal
    fresh_arr: SVal
    lo: SVal
    hi: SVal


def s_width(v: SVal) -> int:
    if isinstance(v, SBVVal):
        return v.width
    if isinstance(v, SFPVal):
        return v.width
    if isinstance(v, SVar):
        return v.width
    if isinstance(v, SUnOp):
        return v.width if v.width else s_width(v.operand)
    if isinstance(v, SBinOp):
        if v.op in ("and", "or", "implies", "eq", "ne", "slt", "sle", "sgt", "sge", "ult", "ule", "ugt", "uge", "feq", "fne", "flt", "fle", "fgt", "fge"):
            return 1
        return v.width if v.width else s_width(v.lhs)
    if isinstance(v, SIte):
        return s_width(v.then_v)
    return 64


def s_is_bool(v: SVal) -> bool:
    if isinstance(v, SBoolVal):
        return True
    if isinstance(v, SVar):
        return v.kind == "bool"
    if isinstance(v, SUnOp):
        return v.op in ("not", "to_bool", "fp_isnan", "fp_isinf", "fp_isfinite")
    if isinstance(v, SBinOp):
        return v.op in ("and", "or", "implies", "eq", "ne", "slt", "sle", "sgt", "sge", "ult", "ule", "ugt", "uge", "feq", "fne", "flt", "fle", "fgt", "fge")
    if isinstance(v, SIte):
        return s_is_bool(v.then_v)
    return False


def s_is_fp(v: SVal) -> bool:
    if isinstance(v, SFPVal):
        return True
    if isinstance(v, SVar):
        return v.kind == "fp"
    if isinstance(v, SUnOp):
        return v.op == "fp_neg"
    if isinstance(v, SBinOp):
        return v.op in ("fadd", "fsub", "fmul", "fdiv")
    if isinstance(v, SIte):
        return s_is_fp(v.then_v)
    return False


def s_not(v: SVal) -> SVal:
    if isinstance(v, SBoolVal):
        return SBoolVal(not v.value)
    if isinstance(v, SUnOp) and v.op == "not":
        return v.operand
    return SUnOp("not", v, width=1)


def s_and(*args: SVal) -> SVal:
    flat: list[SVal] = []
    for a in args:
        if isinstance(a, SBoolVal):
            if not a.value:
                return SBoolVal(False)
            continue
        flat.append(a)
    if not flat:
        return SBoolVal(True)
    res = flat[0]
    for x in flat[1:]:
        res = SBinOp("and", res, x, width=1)
    return res


def s_or(*args: SVal) -> SVal:
    flat: list[SVal] = []
    for a in args:
        if isinstance(a, SBoolVal):
            if a.value:
                return SBoolVal(True)
            continue
        flat.append(a)
    if not flat:
        return SBoolVal(False)
    res = flat[0]
    for x in flat[1:]:
        res = SBinOp("or", res, x, width=1)
    return res


def s_implies(a: SVal, b: SVal) -> SVal:
    if isinstance(a, SBoolVal):
        return b if a.value else SBoolVal(True)
    return SBinOp("implies", a, b, width=1)


def s_sext(v: SVal, width: int) -> SVal:
    cur = s_width(v)
    if cur == width:
        return v
    if isinstance(v, SBVVal):
        # Sign-extend Python int
        mask = (1 << cur) - 1
        val = v.value & mask
        if val & (1 << (cur - 1)):
            val -= 1 << cur
        return SBVVal(val, width)
    if cur > width:
        return SUnOp("trunc", v, width=width)
    return SUnOp("sext", v, width=width)


def s_zext(v: SVal, width: int) -> SVal:
    cur = s_width(v)
    if cur == width:
        return v
    if isinstance(v, SBVVal):
        return SBVVal(v.value & ((1 << cur) - 1), width)
    if cur > width:
        return SUnOp("trunc", v, width=width)
    return SUnOp("zext", v, width=width)


def s_trunc(v: SVal, width: int) -> SVal:
    if s_width(v) == width:
        return v
    if isinstance(v, SBVVal):
        return SBVVal(v.value & ((1 << width) - 1), width)
    return SUnOp("trunc", v, width=width)
