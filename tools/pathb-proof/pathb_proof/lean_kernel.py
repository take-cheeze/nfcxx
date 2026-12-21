"""Lean 4 kernel proof certificate emitter and runner using NfcxxIR.

Modeled after https://github.com/faithandbrave/proof_cpp, adapted to verify
discharged verification conditions with nfcxx's Lean 4 kernel (`lean/NfcxxIR`).
"""

from __future__ import annotations

import os
import re
import shutil
import subprocess
import tempfile
from pathlib import Path

import z3

from .ir_parse import Func
from .symexec import Obligation
from .types import BoolType, IntType

ROOT = Path(__file__).resolve().parents[3]
LEAN_DIR = ROOT / "lean"
NFCXX_IR_EXE = LEAN_DIR / ".lake" / "build" / "bin" / "nfcxx_ir"


def _lean_ident(name: str) -> str:
    clean = re.sub(r"[^A-Za-z0-9_]", "_", name)
    if not clean or clean[0].isdigit():
        clean = "v_" + clean
    if clean in ("in", "let", "if", "then", "else", "fun", "match", "with", "do", "return", "true", "false"):
        clean = clean + "_"
    return clean


class _TranslateFail(Exception):
    pass


def _collect_vars(expr: z3.ExprRef, out: dict[str, z3.ExprRef]) -> None:
    if z3.is_const(expr) and expr.decl().kind() == z3.Z3_OP_UNINTERPRETED:
        out[expr.decl().name()] = expr
        return
    for ch in expr.children():
        _collect_vars(ch, out)


def _z3_to_lean(expr: z3.ExprRef, var_map: dict[str, str]) -> str:
    if z3.is_true(expr):
        return "True"
    if z3.is_false(expr):
        return "False"
    if isinstance(expr, z3.BitVecNumRef):
        return f"({expr.as_signed_long()} : Int)"
    if isinstance(expr, z3.IntNumRef):
        return f"({expr.as_long()} : Int)"
    if z3.is_const(expr) and expr.decl().kind() == z3.Z3_OP_UNINTERPRETED:
        name = expr.decl().name()
        if name not in var_map:
            raise _TranslateFail(f"unknown var {name}")
        return var_map[name]

    kind = expr.decl().kind()
    ch = expr.children()

    if kind == z3.Z3_OP_SIGN_EXT or kind == z3.Z3_OP_ZERO_EXT:
        return _z3_to_lean(ch[0], var_map)
    if kind == z3.Z3_OP_EXTRACT:
        # Only transparent when extracting low bits of a bounded value is not truncating
        raise _TranslateFail("extract")

    if kind == z3.Z3_OP_NOT:
        return f"(¬ {_z3_to_lean(ch[0], var_map)})"
    if kind == z3.Z3_OP_AND:
        parts = [_z3_to_lean(c, var_map) for c in ch]
        return "(" + " ∧ ".join(parts) + ")"
    if kind == z3.Z3_OP_OR:
        parts = [_z3_to_lean(c, var_map) for c in ch]
        return "(" + " ∨ ".join(parts) + ")"
    if kind == z3.Z3_OP_IMPLIES:
        return f"({_z3_to_lean(ch[0], var_map)} → {_z3_to_lean(ch[1], var_map)})"
    if kind == z3.Z3_OP_ITE:
        return f"(if {_z3_to_lean(ch[0], var_map)} then {_z3_to_lean(ch[1], var_map)} else {_z3_to_lean(ch[2], var_map)})"

    if kind == z3.Z3_OP_EQ:
        return f"({_z3_to_lean(ch[0], var_map)} = {_z3_to_lean(ch[1], var_map)})"
    if kind == z3.Z3_OP_DISTINCT and len(ch) == 2:
        return f"({_z3_to_lean(ch[0], var_map)} ≠ {_z3_to_lean(ch[1], var_map)})"
    if kind in (z3.Z3_OP_SLT, z3.Z3_OP_LT):
        return f"({_z3_to_lean(ch[0], var_map)} < {_z3_to_lean(ch[1], var_map)})"
    if kind in (z3.Z3_OP_SLEQ, z3.Z3_OP_LE):
        return f"({_z3_to_lean(ch[0], var_map)} ≤ {_z3_to_lean(ch[1], var_map)})"
    if kind in (z3.Z3_OP_SGT, z3.Z3_OP_GT):
        return f"({_z3_to_lean(ch[0], var_map)} > {_z3_to_lean(ch[1], var_map)})"
    if kind in (z3.Z3_OP_SGEQ, z3.Z3_OP_GE):
        return f"({_z3_to_lean(ch[0], var_map)} ≥ {_z3_to_lean(ch[1], var_map)})"

    if kind in (z3.Z3_OP_BADD, z3.Z3_OP_ADD):
        return "(" + " + ".join(_z3_to_lean(c, var_map) for c in ch) + ")"
    if kind in (z3.Z3_OP_BSUB, z3.Z3_OP_SUB):
        return f"({_z3_to_lean(ch[0], var_map)} - {_z3_to_lean(ch[1], var_map)})"
    if kind in (z3.Z3_OP_BNEG, z3.Z3_OP_UMINUS):
        return f"(-{_z3_to_lean(ch[0], var_map)})"
    if kind in (z3.Z3_OP_BMUL, z3.Z3_OP_MUL):
        # omega handles multiplication by a constant
        if isinstance(ch[0], (z3.BitVecNumRef, z3.IntNumRef)) or isinstance(ch[1], (z3.BitVecNumRef, z3.IntNumRef)):
            return f"({_z3_to_lean(ch[0], var_map)} * {_z3_to_lean(ch[1], var_map)})"
        raise _TranslateFail("nonlinear mul")
    if kind in (z3.Z3_OP_BSDIV, z3.Z3_OP_IDIV):
        if isinstance(ch[1], (z3.BitVecNumRef, z3.IntNumRef)):
            d = ch[1].as_signed_long() if isinstance(ch[1], z3.BitVecNumRef) else ch[1].as_long()
            if d > 0:
                return f"({_z3_to_lean(ch[0], var_map)} / ({d} : Int))"
        raise _TranslateFail("symbolic/nonpos div")

    raise _TranslateFail(f"unsupported z3 op {kind}")


def emit_lean_proofs(
    func_vcs: list[tuple[Func, list[Obligation]]],
    source_name: str,
) -> tuple[str, int, int]:
    """Generate a Lean 4 file checking proved VCs with `NfcxxIR` and `omega`.

    Returns `(lean_source, lean_checked_count, total_vc_count)`.
    """
    lines: list[str] = [
        "import NfcxxIR",
        "",
        f"/-! Lean 4 kernel proof certificate for `{source_name}`",
        "    Generated by `pathb-proof` (modeled after https://github.com/faithandbrave/proof_cpp).",
        "-/",
        "",
        "namespace NfcxxProofCert",
        "",
    ]
    lean_checked = 0
    total_vcs = 0
    vc_idx = 0

    for func, obs in func_vcs:
        param_types: dict[str, IntType | BoolType] = {}
        for p in func.params:
            if isinstance(p.ty, (IntType, BoolType)):
                param_types[p.name] = p.ty

        lines.append(f"-- Function: {func.demangled} [{func.name}]")
        for ob in obs:
            total_vcs += 1
            vc_idx += 1
            try:
                raw_vars: dict[str, z3.ExprRef] = {}
                for pc in ob.path_cond:
                    _collect_vars(pc, raw_vars)
                _collect_vars(ob.condition, raw_vars)

                var_map: dict[str, str] = {}
                binders: list[str] = []
                range_hyps: list[str] = []
                for vname, vexpr in sorted(raw_vars.items()):
                    lid = _lean_ident(vname)
                    var_map[vname] = lid
                    if z3.is_bool(vexpr):
                        binders.append(f"({lid} : Bool)")
                    elif isinstance(vexpr, z3.BitVecRef):
                        binders.append(f"({lid} : Int)")
                        pty = param_types.get(vname)
                        if isinstance(pty, IntType):
                            range_hyps.append(f"(h_rng_{lid} : {pty.min_value} ≤ {lid} ∧ {lid} ≤ {pty.max_value})")
                        elif vexpr.size() in (8, 16, 32, 64):
                            w = vexpr.size()
                            smin = -(1 << (w - 1))
                            smax = (1 << (w - 1)) - 1
                            range_hyps.append(f"(h_rng_{lid} : {smin} ≤ {lid} ∧ {lid} ≤ {smax})")
                    else:
                        raise _TranslateFail("non-int var")

                hyps: list[str] = []
                for hi, pc in enumerate(ob.path_cond):
                    hyps.append(f"(h_{hi} : {_z3_to_lean(pc, var_map)})")

                goal = _z3_to_lean(ob.condition, var_map)
                all_binders = " ".join(binders + range_hyps + hyps)
                thm_name = f"vc_{vc_idx}_{_lean_ident(func.demangled)}"
                tactic = "decide" if not binders else "omega"
                lines.append(f"theorem {thm_name} {all_binders} :")
                lines.append(f"    {goal} := by")
                lines.append(f"  {tactic}")
                lines.append("")
                lean_checked += 1
            except _TranslateFail as e:
                lines.append(f"-- vc_{vc_idx} ({ob.kind}): discharged by Z3 ({e})")
                lines.append("")

    lines.append("end NfcxxProofCert")
    lines.append("")
    return "\n".join(lines), lean_checked, total_vcs


def _find_lake() -> str | None:
    lake = shutil.which("lake")
    if lake:
        return lake
    elan_lake = Path.home() / ".elan" / "bin" / "lake"
    if elan_lake.is_file():
        return str(elan_lake)
    return None


def check_with_lean_kernel(
    ir_text: str,
    lean_source: str,
) -> tuple[bool, str]:
    """Run `nfcxx_ir proof` on the IR and `lake env lean` on the Lean proof certificate."""
    lake = _find_lake()
    if lake is None:
        return False, "lake (Lean 4) not found on PATH or ~/.elan/bin"

    env = os.environ.copy()
    elan_bin = str(Path.home() / ".elan" / "bin")
    if elan_bin not in env.get("PATH", ""):
        env["PATH"] = f"{elan_bin}:{env.get('PATH', '')}"

    with tempfile.TemporaryDirectory(prefix="pathb-lean-") as tmp:
        tmp_dir = Path(tmp)
        ir_path = tmp_dir / "module.ir"
        lean_path = tmp_dir / "ProofCert.lean"
        ir_path.write_text(ir_text, encoding="utf-8")
        lean_path.write_text(lean_source, encoding="utf-8")

        summary_line = ""
        if NFCXX_IR_EXE.is_file():
            p1 = subprocess.run([str(NFCXX_IR_EXE), "proof", str(ir_path)], capture_output=True, text=True, env=env)
            if p1.returncode != 0:
                return False, f"nfcxx_ir proof failed:\n{p1.stderr}{p1.stdout}"
            summary_line = p1.stdout.strip()

        p2 = subprocess.run(
            [lake, "env", "lean", str(lean_path)],
            cwd=str(LEAN_DIR),
            capture_output=True,
            text=True,
            env=env,
        )
        if p2.returncode != 0:
            return False, f"Lean 4 kernel check failed:\n{p2.stderr}{p2.stdout}"
        return True, summary_line
