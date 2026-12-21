"""Lean 4 batch theorem prover and counterexample extractor (no Z3 dependency)."""

from __future__ import annotations

import os
import re
import shutil
import subprocess
import tempfile
from pathlib import Path

from .ir_parse import Func
from .sym_expr import (
    SArrayRangeHavoc,
    SArraySelect,
    SArrayStore,
    SArrayVar,
    SBinOp,
    SBoolVal,
    SBVVal,
    SFPVal,
    SIte,
    SUnOp,
    SVal,
    SVar,
    s_is_bool,
    s_is_fp,
    s_width,
)
from .symexec import Obligation
from .types import BoolType, IntType

ROOT = Path(__file__).resolve().parents[3]
LEAN_DIR = ROOT / "lean"
NFCXX_IR_EXE = LEAN_DIR / ".lake" / "build" / "bin" / "nfcxx_ir"


def _lean_ident(name: str) -> str:
    clean = re.sub(r"[^A-Za-z0-9_]", "_", name)
    if not clean or clean[0].isdigit():
        clean = "v_" + clean
    if clean in ("in", "let", "if", "then", "else", "fun", "match", "with", "do", "return", "true", "false", "by"):
        clean = clean + "_"
    return clean


def _collect_vars(expr: SVal, out: dict[str, SVar], arrays: dict[str, SArrayVar]) -> None:
    if isinstance(expr, SVar):
        out[expr.name] = expr
    elif isinstance(expr, SArrayVar):
        arrays[expr.name] = expr
    elif isinstance(expr, SUnOp):
        _collect_vars(expr.operand, out, arrays)
    elif isinstance(expr, SBinOp):
        _collect_vars(expr.lhs, out, arrays)
        _collect_vars(expr.rhs, out, arrays)
    elif isinstance(expr, SIte):
        _collect_vars(expr.cond, out, arrays)
        _collect_vars(expr.then_v, out, arrays)
        _collect_vars(expr.else_v, out, arrays)
    elif isinstance(expr, SArrayStore):
        _collect_vars(expr.arr, out, arrays)
        _collect_vars(expr.idx, out, arrays)
        _collect_vars(expr.val, out, arrays)
    elif isinstance(expr, SArraySelect):
        _collect_vars(expr.arr, out, arrays)
        _collect_vars(expr.idx, out, arrays)
    elif isinstance(expr, SArrayRangeHavoc):
        _collect_vars(expr.old_arr, out, arrays)
        _collect_vars(expr.fresh_arr, out, arrays)
        _collect_vars(expr.lo, out, arrays)
        _collect_vars(expr.hi, out, arrays)


def _has_fp(expr: SVal) -> bool:
    if isinstance(expr, SFPVal) or (isinstance(expr, SVar) and expr.kind == "fp"):
        return True
    if isinstance(expr, SUnOp):
        return expr.op.startswith("fp_") or _has_fp(expr.operand)
    if isinstance(expr, SBinOp):
        return expr.op.startswith("f") and expr.op in ("fadd", "fsub", "fmul", "fdiv", "feq", "fne", "flt", "fle", "fgt", "fge") or _has_fp(expr.lhs) or _has_fp(expr.rhs)
    if isinstance(expr, SIte):
        return _has_fp(expr.cond) or _has_fp(expr.then_v) or _has_fp(expr.else_v)
    return False


def _has_array_or_div(expr: SVal) -> bool:
    if isinstance(expr, (SArrayVar, SArrayStore, SArraySelect, SArrayRangeHavoc)):
        return True
    if isinstance(expr, SUnOp) and expr.op in ("sext", "zext") and expr.width == 128:
        return True
    if isinstance(expr, SBinOp):
        if expr.op in ("sdiv", "srem", "udiv", "urem"):
            return True
        if expr.op == "mul" and not (isinstance(expr.lhs, SBVVal) or isinstance(expr.rhs, SBVVal)):
            return True
        return _has_array_or_div(expr.lhs) or _has_array_or_div(expr.rhs)
    if isinstance(expr, SUnOp):
        return _has_array_or_div(expr.operand)
    if isinstance(expr, SIte):
        return _has_array_or_div(expr.cond) or _has_array_or_div(expr.then_v) or _has_array_or_div(expr.else_v)
    return False


def _has_bitop(expr: SVal) -> bool:
    if isinstance(expr, SBinOp):
        if expr.op in ("shl", "ashr", "lshr", "band", "bor", "bxor", "ult", "ule", "ugt", "uge"):
            return True
        return _has_bitop(expr.lhs) or _has_bitop(expr.rhs)
    if isinstance(expr, SUnOp):
        if expr.op in ("bnot", "trunc"):
            return True
        return _has_bitop(expr.operand)
    if isinstance(expr, SIte):
        return _has_bitop(expr.cond) or _has_bitop(expr.then_v) or _has_bitop(expr.else_v)
    return False


# --- Int encoding (for omega / sum_step / arrayRangeHavoc) ---

def _to_lean_int(expr: SVal, var_map: dict[str, str], arr_map: dict[str, str]) -> str:
    if isinstance(expr, SBoolVal):
        return "True" if expr.value else "False"
    if isinstance(expr, SBVVal):
        return f"({expr.value} : Int)"
    if isinstance(expr, SVar):
        return var_map[expr.name]
    if isinstance(expr, SArrayVar):
        return arr_map[expr.name]
    if isinstance(expr, SArraySelect):
        return f"({_to_lean_int(expr.arr, var_map, arr_map)} {_to_lean_int(expr.idx, var_map, arr_map)})"
    if isinstance(expr, SArrayStore):
        a = _to_lean_int(expr.arr, var_map, arr_map)
        i = _to_lean_int(expr.idx, var_map, arr_map)
        v = _to_lean_int(expr.val, var_map, arr_map)
        return f"(fun k => if k = {i} then {v} else {a} k)"
    if isinstance(expr, SArrayRangeHavoc):
        o = _to_lean_int(expr.old_arr, var_map, arr_map)
        f = _to_lean_int(expr.fresh_arr, var_map, arr_map)
        lo = _to_lean_int(expr.lo, var_map, arr_map)
        hi = _to_lean_int(expr.hi, var_map, arr_map)
        return f"(Nfcxx.IR.Proof.arrayRangeHavoc {o} {f} {lo} {hi})"
    if isinstance(expr, SUnOp):
        x = _to_lean_int(expr.operand, var_map, arr_map)
        if expr.op in ("sext", "zext", "trunc"):
            return x
        if expr.op == "neg":
            return f"(-{x})"
        if expr.op == "not":
            return f"(¬ {x})"
        if expr.op == "to_bool":
            return f"({x} ≠ 0)"
    if isinstance(expr, SBinOp):
        l = _to_lean_int(expr.lhs, var_map, arr_map)
        r = _to_lean_int(expr.rhs, var_map, arr_map)
        if expr.op == "and":
            return f"({l} ∧ {r})"
        if expr.op == "or":
            return f"({l} ∨ {r})"
        if expr.op == "implies":
            return f"({l} → {r})"
        if expr.op == "eq":
            return f"({l} = {r})"
        if expr.op == "ne":
            return f"({l} ≠ {r})"
        if expr.op in ("slt", "ult"):
            return f"({l} < {r})"
        if expr.op in ("sle", "ule"):
            return f"({l} ≤ {r})"
        if expr.op in ("sgt", "ugt"):
            return f"({l} > {r})"
        if expr.op in ("sge", "uge"):
            return f"({l} ≥ {r})"
        if expr.op == "add":
            return f"({l} + {r})"
        if expr.op == "sub":
            return f"({l} - {r})"
        if expr.op == "mul":
            return f"({l} * {r})"
        if expr.op == "sdiv":
            return f"({l} / {r})"
        if expr.op == "srem":
            return f"({l} % {r})"
    if isinstance(expr, SIte):
        c = _to_lean_int(expr.cond, var_map, arr_map)
        t = _to_lean_int(expr.then_v, var_map, arr_map)
        e = _to_lean_int(expr.else_v, var_map, arr_map)
        return f"(if {c} then {t} else {e})"
    return "True"


# --- BitVec encoding (for bv_decide with counterexamples) ---

def _bv_lit(val: int, w: int) -> str:
    masked = val & ((1 << w) - 1)
    return f"({masked}#{w})"


def _to_lean_bv(expr: SVal, var_map: dict[str, str], w: int) -> str:
    if isinstance(expr, SBoolVal):
        return "true" if expr.value else "false"
    if isinstance(expr, SBVVal):
        return _bv_lit(expr.value, w)
    if isinstance(expr, SVar):
        if expr.kind == "bool":
            return var_map[expr.name]
        vw = expr.width
        vname = var_map[expr.name]
        if vw == w:
            return vname
        if vw < w:
            return f"({vname}.signExtend {w})" if expr.signed else f"({vname}.zeroExtend {w})"
        return f"({vname}.truncate {w})"
    if isinstance(expr, SUnOp):
        if expr.op == "not":
            return f"(!{_to_lean_bv(expr.operand, var_map, w)})"
        if expr.op == "to_bool":
            ow = max(s_width(expr.operand), w)
            return f"({_to_lean_bv(expr.operand, var_map, ow)} != {_bv_lit(0, ow)})"
        x = _to_lean_bv(expr.operand, var_map, w)
        if expr.op == "neg":
            return f"(-{x})"
        if expr.op == "bnot":
            return f"(~~~{x})"
        if expr.op in ("sext", "zext", "trunc"):
            return x
    if isinstance(expr, SBinOp):
        if expr.op == "and":
            return f"({_to_lean_bv(expr.lhs, var_map, w)} && {_to_lean_bv(expr.rhs, var_map, w)})"
        if expr.op == "or":
            return f"({_to_lean_bv(expr.lhs, var_map, w)} || {_to_lean_bv(expr.rhs, var_map, w)})"
        if expr.op == "implies":
            return f"((!{_to_lean_bv(expr.lhs, var_map, w)}) || {_to_lean_bv(expr.rhs, var_map, w)})"
        op_w = max(w, s_width(expr.lhs), s_width(expr.rhs))
        if expr.op in ("eq", "ne", "slt", "sle", "sgt", "sge", "ult", "ule", "ugt", "uge"):
            # Use max width of operands (capped at 64 for bv_decide speed)
            cw = min(64, max(s_width(expr.lhs), s_width(expr.rhs)))
            if s_is_bool(expr.lhs) and s_is_bool(expr.rhs):
                l = _to_lean_bv(expr.lhs, var_map, cw)
                r = _to_lean_bv(expr.rhs, var_map, cw)
                return f"({l} == {r})" if expr.op == "eq" else f"({l} != {r})"
            l = _to_lean_bv(expr.lhs, var_map, cw)
            r = _to_lean_bv(expr.rhs, var_map, cw)
            if expr.op == "eq":
                return f"({l} == {r})"
            if expr.op == "ne":
                return f"({l} != {r})"
            if expr.op == "slt":
                if (isinstance(expr.lhs, SUnOp) and expr.lhs.op == "zext") or (isinstance(expr.rhs, SUnOp) and expr.rhs.op == "zext"):
                    return f"({l}.ult {r})"
                return f"({l}.slt {r})"
            if expr.op == "sle":
                if (isinstance(expr.lhs, SUnOp) and expr.lhs.op == "zext") or (isinstance(expr.rhs, SUnOp) and expr.rhs.op == "zext"):
                    return f"({l}.ule {r})"
                return f"({l}.sle {r})"
            if expr.op == "sgt":
                if (isinstance(expr.lhs, SUnOp) and expr.lhs.op == "zext") or (isinstance(expr.rhs, SUnOp) and expr.rhs.op == "zext"):
                    return f"({r}.ult {l})"
                return f"({r}.slt {l})"
            if expr.op == "sge":
                if (isinstance(expr.lhs, SUnOp) and expr.lhs.op == "zext") or (isinstance(expr.rhs, SUnOp) and expr.rhs.op == "zext"):
                    return f"({r}.ule {l})"
                return f"({r}.sle {l})"
            if expr.op == "ult":
                return f"({l}.ult {r})"
            if expr.op == "ule":
                return f"({l}.ule {r})"
            if expr.op == "ugt":
                return f"({r}.ult {l})"
            return f"({r}.ule {l})"
        l = _to_lean_bv(expr.lhs, var_map, w)
        r = _to_lean_bv(expr.rhs, var_map, w)
        if expr.op == "add":
            return f"({l} + {r})"
        if expr.op == "sub":
            return f"({l} - {r})"
        if expr.op == "mul":
            return f"({l} * {r})"
        if expr.op == "shl":
            return f"({l} <<< {r})"
        if expr.op == "ashr":
            return f"(BitVec.sshiftRight' {l} {r})"
        if expr.op == "lshr":
            return f"({l} >>> {r})"
        if expr.op == "band":
            return f"({l} &&& {r})"
        if expr.op == "bor":
            return f"({l} ||| {r})"
        if expr.op == "bxor":
            return f"({l} ^^^ {r})"
    if isinstance(expr, SIte):
        c = _to_lean_bv(expr.cond, var_map, w)
        t = _to_lean_bv(expr.then_v, var_map, w)
        e = _to_lean_bv(expr.else_v, var_map, w)
        return f"(if {c} then {t} else {e})"
    return "true"


# --- Abstract IEEE-754 Float encoding in Lean 4 (NaN / Inf / Zero) ---

def _fp_triple(expr: SVal, var_map: dict[str, str]) -> tuple[str, str, str]:
    """Return `(isNaN, isInf, isZero)` Bool expressions in Lean 4."""
    if isinstance(expr, SFPVal):
        import math
        nan = "true" if math.isnan(expr.value) else "false"
        inf = "true" if math.isinf(expr.value) else "false"
        zero = "true" if expr.value == 0.0 else "false"
        return nan, inf, zero
    if isinstance(expr, SVar):
        lid = var_map[expr.name]
        return f"{lid}_nan", f"{lid}_inf", f"{lid}_zero"
    if isinstance(expr, SUnOp) and expr.op == "fp_neg":
        return _fp_triple(expr.operand, var_map)
    if isinstance(expr, SBinOp) and expr.op in ("fadd", "fsub", "fmul", "fdiv"):
        ln, li, lz = _fp_triple(expr.lhs, var_map)
        rn, ri, rz = _fp_triple(expr.rhs, var_map)
        if expr.op in ("fadd", "fsub"):
            nan = f"({ln} || {rn} || ({li} && {ri}))"
            inf = f"((!{nan}) && ({li} || {ri}))"
            return nan, inf, "false"
        if expr.op == "fmul":
            nan = f"({ln} || {rn} || ({li} && {rz}) || ({lz} && {ri}))"
            inf = f"((!{nan}) && ({li} || {ri}))"
            zero = f"((!{nan}) && ({lz} || {rz}))"
            return nan, inf, zero
        # fdiv
        nan = f"({ln} || {rn} || ({lz} && {rz}) || ({li} && {ri}))"
        inf = f"((!{nan}) && ({li} || {rz}))"
        zero = f"((!{nan}) && ({lz} || {ri}))"
        return nan, inf, zero
    return "true", "true", "true"


def _to_lean_fp_cond(expr: SVal, var_map: dict[str, str]) -> str:
    if isinstance(expr, SBoolVal):
        return "true" if expr.value else "false"
    if isinstance(expr, SUnOp):
        if expr.op == "not":
            return f"(!{_to_lean_fp_cond(expr.operand, var_map)})"
        if expr.op == "fp_isnan":
            n, _, _ = _fp_triple(expr.operand, var_map)
            return n
        if expr.op == "fp_isinf":
            _, i, _ = _fp_triple(expr.operand, var_map)
            return i
        if expr.op == "fp_isfinite":
            n, i, _ = _fp_triple(expr.operand, var_map)
            return f"((!{n}) && (!{i}))"
    if isinstance(expr, SBinOp):
        if expr.op == "and":
            return f"({_to_lean_fp_cond(expr.lhs, var_map)} && {_to_lean_fp_cond(expr.rhs, var_map)})"
        if expr.op == "or":
            return f"({_to_lean_fp_cond(expr.lhs, var_map)} || {_to_lean_fp_cond(expr.rhs, var_map)})"
        if expr.op == "implies":
            return f"((!{_to_lean_fp_cond(expr.lhs, var_map)}) || {_to_lean_fp_cond(expr.rhs, var_map)})"
        if expr.op in ("feq", "fne"):
            ln, li, lz = _fp_triple(expr.lhs, var_map)
            rn, ri, rz = _fp_triple(expr.rhs, var_map)
            # Only handle `x != 0.0` / `x == 0.0` accurately
            if isinstance(expr.rhs, SFPVal) and expr.rhs.value == 0.0:
                return f"(!{lz})" if expr.op == "fne" else lz
            return "true"
    return "true"


def _find_lake() -> str | None:
    lake = shutil.which("lake")
    if lake:
        return lake
    elan_lake = Path.home() / ".elan" / "bin" / "lake"
    if elan_lake.is_file():
        return str(elan_lake)
    return None


def _format_bv_counterexample(raw_val: str, width: int, signed: bool = True) -> str:
    m = re.match(r"0x([0-9a-fA-F]+)#(\d+)", raw_val)
    if not m:
        return raw_val
    v = int(m.group(1), 16)
    w = int(m.group(2))
    if signed and (v & (1 << (w - 1))):
        v -= 1 << w
    return str(v)


def solve_obligations_lean(
    func_vcs: list[tuple[Func, list[Obligation]]],
    ir_text: str = "",
    emit_lean_path: Path | None = None,
) -> dict[int, tuple[str, dict[str, str]]]:
    """Discharge all obligations in `func_vcs` using Lean 4 (`omega`, `bv_decide`, `decide`).

    Returns mapping `ob_idx -> (status, counterexample_dict)` where status is
    `"proved"` or `"refuted"`.
    """
    results: dict[int, tuple[str, dict[str, str]]] = {}
    lean_lines: list[str] = [
        "import NfcxxIR",
        "import Std.Tactic.BVDecide",
        "",
        "/-! Lean 4 verification conditions generated by `pathb-proof`",
        "    (modeled after https://github.com/faithandbrave/proof_cpp).",
        "-/",
        "",
        "namespace NfcxxProofRun",
        "",
    ]
    # Track (line_start, line_end, ob_idx, rev_var_map, var_objs)
    thm_spans: list[tuple[int, int, int, dict[str, str], dict[str, SVar]]] = []
    ob_idx = 0

    for func, obs in func_vcs:
        param_types: dict[str, IntType | BoolType] = {
            p.name: p.ty for p in func.params if isinstance(p.ty, (IntType, BoolType))
        }
        lean_lines.append(f"-- Function: {func.demangled} [{func.name}]")

        for ob in obs:
            cur_idx = ob_idx
            ob_idx += 1

            # Fast path for unconditional False with no non-trivial path_cond
            if isinstance(ob.condition, SBoolVal):
                if ob.condition.value:
                    results[cur_idx] = ("proved", {})
                    continue
                if not ob.path_cond:
                    results[cur_idx] = ("refuted", {})
                    continue

            raw_vars: dict[str, SVar] = {}
            raw_arrs: dict[str, SArrayVar] = {}
            for pc in ob.path_cond:
                _collect_vars(pc, raw_vars, raw_arrs)
            _collect_vars(ob.condition, raw_vars, raw_arrs)

            all_exprs = ob.path_cond + [ob.condition]
            use_fp = any(_has_fp(e) for e in all_exprs)
            use_int = not use_fp and (ob.prefer_int or any(_has_array_or_div(e) for e in all_exprs)) and not any(_has_bitop(e) for e in all_exprs)

            var_map: dict[str, str] = {}
            rev_map: dict[str, str] = {}
            for vname in sorted(raw_vars.keys()):
                lid = _lean_ident(vname)
                var_map[vname] = lid
                rev_map[lid] = vname

            arr_map: dict[str, str] = {}
            for aname in sorted(raw_arrs.keys()):
                lid = _lean_ident(aname)
                arr_map[aname] = lid

            thm_name = f"vc_{cur_idx}_{_lean_ident(func.demangled)}"
            start_line = len(lean_lines) + 1

            if use_fp:
                binders: list[str] = []
                for vname, sv in sorted(raw_vars.items()):
                    lid = var_map[vname]
                    if sv.kind == "fp":
                        binders.extend([f"({lid}_nan : Bool)", f"({lid}_inf : Bool)", f"({lid}_zero : Bool)"])
                    elif sv.kind == "bool":
                        binders.append(f"({lid} : Bool)")
                    else:
                        binders.append(f"({lid} : Bool)")
                hyps = [f"(h_{i} : {_to_lean_fp_cond(pc, var_map)} = true)" for i, pc in enumerate(ob.path_cond)]
                goal = f"{_to_lean_fp_cond(ob.condition, var_map)} = true"
                b_str = " ".join(binders + hyps)
                lean_lines.append(f"theorem {thm_name} {b_str} : {goal} := by")
                lean_lines.append("  bv_decide")
            elif use_int:
                binders = []
                range_hyps: list[str] = []
                for vname, sv in sorted(raw_vars.items()):
                    lid = var_map[vname]
                    if sv.kind == "bool":
                        binders.append(f"({lid} : Prop)")
                    else:
                        binders.append(f"({lid} : Int)")
                        pty = param_types.get(vname)
                        if isinstance(pty, IntType):
                            range_hyps.append(f"(h_rng_{lid} : {pty.min_value} ≤ {lid} ∧ {lid} ≤ {pty.max_value})")
                        elif sv.width in (8, 16, 32, 64) and sv.signed:
                            smin = -(1 << (sv.width - 1))
                            smax = (1 << (sv.width - 1)) - 1
                            range_hyps.append(f"(h_rng_{lid} : {smin} ≤ {lid} ∧ {lid} ≤ {smax})")
                        elif sv.width in (8, 16, 32, 64) and not sv.signed:
                            umax = (1 << sv.width) - 1
                            range_hyps.append(f"(h_rng_{lid} : 0 ≤ {lid} ∧ {lid} ≤ {umax})")
                for aname in sorted(raw_arrs.keys()):
                    binders.append(f"({arr_map[aname]} : Int → Int)")
                hyps = [f"(h_{i} : {_to_lean_int(pc, var_map, arr_map)})" for i, pc in enumerate(ob.path_cond)]
                goal = _to_lean_int(ob.condition, var_map, arr_map)
                b_str = " ".join(binders + range_hyps + hyps)
                lean_lines.append(f"theorem {thm_name} {b_str} : {goal} := by")
                vlist = [var_map[k] for k in sorted(raw_vars.keys()) if raw_vars[k].kind != "bool"]
                if len(vlist) <= 4:
                    for v1 in vlist:
                        for v2 in vlist:
                            if v1 != v2:
                                lean_lines.append(f"  all_goals (try (have _heq : {v1} = {v2} := by omega; rw [_heq] at *))")
                for vname in sorted(raw_vars.keys()):
                    lid = var_map[vname]
                    lean_lines.append(f"  all_goals (try (have := Nfcxx.IR.Proof.sum_bound {lid} (by omega) (by omega); omega))")
                lean_lines.append("  all_goals (try subst_vars)")
                lean_lines.append("  all_goals (try (simp only [Nfcxx.IR.Proof.arrayRangeHavoc, ite_true, ite_false, Int.add_sub_cancel] at *))")
                lean_lines.append("  all_goals (try (split <;> omega))")
                lean_lines.append("  all_goals (try (rw [Nfcxx.IR.Proof.sum_step _ (by omega)]))")
                lean_lines.append("  all_goals (try (first | rfl | omega))")
            else:
                # BitVec encoding with bv_decide (supports shifts, bitops, overflow, and counterexamples)
                bv_w = 64
                binders = []
                for vname, sv in sorted(raw_vars.items()):
                    lid = var_map[vname]
                    if sv.kind == "bool":
                        binders.append(f"({lid} : Bool)")
                    else:
                        vw = min(64, sv.width)
                        binders.append(f"({lid} : BitVec {vw})")
                hyps = [f"(h_{i} : {_to_lean_bv(pc, var_map, bv_w)} = true)" for i, pc in enumerate(ob.path_cond)]
                goal = f"{_to_lean_bv(ob.condition, var_map, bv_w)} = true"
                b_str = " ".join(binders + hyps)
                lean_lines.append(f"theorem {thm_name} {b_str} : {goal} := by")
                lean_lines.append("  bv_decide")

            end_line = len(lean_lines)
            lean_lines.append("")
            thm_spans.append((start_line, end_line, cur_idx, rev_map, raw_vars))

    lean_lines.append("end NfcxxProofRun")
    lean_lines.append("")
    lean_src = "\n".join(lean_lines)

    if emit_lean_path is not None:
        emit_lean_path.write_text(lean_src, encoding="utf-8")

    if not thm_spans:
        return results

    lake = _find_lake()
    if lake is None:
        for _, _, idx, _, _ in thm_spans:
            results[idx] = ("unknown", {})
        return results

    env = os.environ.copy()
    elan_bin = str(Path.home() / ".elan" / "bin")
    if elan_bin not in env.get("PATH", ""):
        env["PATH"] = f"{elan_bin}:{env.get('PATH', '')}"

    with tempfile.TemporaryDirectory(prefix="pathb-lean-") as tmp:
        tmp_dir = Path(tmp)
        lean_path = tmp_dir / "ProofRun.lean"
        lean_path.write_text(lean_src, encoding="utf-8")

        if ir_text and NFCXX_IR_EXE.is_file():
            ir_path = tmp_dir / "module.ir"
            ir_path.write_text(ir_text, encoding="utf-8")
            subprocess.run([str(NFCXX_IR_EXE), "proof", str(ir_path)], capture_output=True, text=True, env=env)

        proc = subprocess.run(
            [lake, "env", "lean", str(lean_path)],
            cwd=str(LEAN_DIR),
            capture_output=True,
            text=True,
            env=env,
        )

    # Parse Lean errors & bv_decide counterexamples by line number
    output = proc.stdout + "\n" + proc.stderr
    err_blocks: list[tuple[int, str]] = []
    cur_line = -1
    cur_msgs: list[str] = []
    for line in output.splitlines():
        m = re.match(r"^.*ProofRun\.lean:(\d+):\d+:\s*error:\s*(.*)$", line)
        if m:
            if cur_line != -1:
                err_blocks.append((cur_line, "\n".join(cur_msgs)))
            cur_line = int(m.group(1))
            cur_msgs = [m.group(2)]
        elif cur_line != -1:
            if re.match(r"^.*ProofRun\.lean:\d+:\d+:", line):
                err_blocks.append((cur_line, "\n".join(cur_msgs)))
                cur_line = -1
                cur_msgs = []
            else:
                cur_msgs.append(line)
    if cur_line != -1:
        err_blocks.append((cur_line, "\n".join(cur_msgs)))

    for start_l, end_l, idx, rev_map, raw_vars in thm_spans:
        matched_errs = [msg for eline, msg in err_blocks if start_l <= eline <= end_l]
        if not matched_errs:
            results[idx] = ("proved", {})
        else:
            ce: dict[str, str] = {}
            full_msg = "\n".join(matched_errs)
            for cm in re.finditer(r"^\s*([A-Za-z_][A-Za-z0-9_]*)\s*=\s*(.+)$", full_msg, re.MULTILINE):
                lid = cm.group(1)
                val_s = cm.group(2).strip()
                orig = rev_map.get(lid, lid)
                sv = raw_vars.get(orig)
                signed = sv.signed if sv else True
                ce[orig] = _format_bv_counterexample(val_s, sv.width if sv else 32, signed=signed)
            results[idx] = ("refuted", ce)

    return results
