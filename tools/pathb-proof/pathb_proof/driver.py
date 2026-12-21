"""CLI driver for Path B proof verification."""

from __future__ import annotations

import argparse
import os
import re
import subprocess
import sys
from pathlib import Path

import z3

from . import lean_kernel, spec as spec_mod
from .ir_parse import Func, Module, demangle, parse_module
from .symexec import Obligation, UnsupportedConstruct, Verifier
from .target import Environment, LanguageModel, TargetInfo

ROOT = Path(__file__).resolve().parents[3]
PATHB_DUMP = ROOT / "scripts" / "pathb-dump.rb"
CONTRACT_HEADER = ROOT / "lib" / "proof_cpp_contract.h"


def _emit_pathb_ir(source: Path, std: str, extra_args: list[str], include_contract_header: bool) -> str:
    ruby = os.environ.get("RUBY", "ruby")
    cmd = [ruby, str(PATHB_DUMP), "--ir", "--proof", f"-std={std}"]
    if include_contract_header and CONTRACT_HEADER.exists():
        cmd.extend(["-include", str(CONTRACT_HEADER)])
    cmd.extend(extra_args)
    cmd.append(str(source))
    proc = subprocess.run(cmd, capture_output=True, text=True)
    if proc.returncode != 0:
        raise SystemExit(f"pathb-proof: front end failed on {source}:\n{proc.stderr}")
    return proc.stdout


def _format_val(val: z3.ExprRef) -> str:
    if z3.is_true(val):
        return "true"
    if z3.is_false(val):
        return "false"
    if isinstance(val, z3.BitVecNumRef):
        return str(val.as_signed_long())
    if isinstance(val, z3.FPNumRef):
        return str(val)
    return str(val)


def _solve_obligation(ob: Obligation, timeout_ms: int = 5000) -> tuple[str, dict[str, str]]:
    s = z3.Solver()
    s.set("timeout", timeout_ms)
    for c in ob.path_cond:
        s.add(c)
    s.add(z3.Not(ob.condition))
    res = s.check()
    if res == z3.unsat:
        return "proved", {}
    if res == z3.sat:
        m = s.model()
        ce: dict[str, str] = {}
        for name, expr in ob.watched.items():
            try:
                ev = m.eval(expr, model_completion=True)
                ce[name] = _format_val(ev)
            except Exception:
                pass
        return "refuted", ce
    return "unknown", {}


def _find_lock_cycle(edges: list[tuple[str, str]]) -> list[str] | None:
    adj: dict[str, list[str]] = {}
    for a, b in edges:
        adj.setdefault(a, []).append(b)
    state: dict[str, int] = {}  # 0=unvisited, 1=visiting, 2=done
    parent: dict[str, str] = {}

    def dfs(u: str) -> list[str] | None:
        state[u] = 1
        for v in adj.get(u, []):
            if state.get(v, 0) == 1:
                cyc = [v, u]
                cur = u
                while cur != v and cur in parent:
                    cur = parent[cur]
                    cyc.append(cur)
                cyc.reverse()
                return cyc
            if state.get(v, 0) == 0:
                parent[v] = u
                res = dfs(v)
                if res:
                    return res
        state[u] = 2
        return None

    for node in list(adj.keys()):
        if state.get(node, 0) == 0:
            res = dfs(node)
            if res:
                return res
    return None


def _is_user_function(func: Func, source_name: str) -> bool:
    if re.match(r"^_ZN?[KR]*(?:St|9__gnu_cxx|11__gnu_debug)\d*", func.name):
        return False
    if func.name.startswith("_ZSt"):
        return False
    if re.match(r"^_Z\d+__gthread", func.name):
        return False
    if func.name in ("_ZnwmPv", "_ZnamPv", "_ZdlPvS_", "_ZdaPvS_"):
        return False
    return True


def verify_module(
    module: Module,
    specs_map: dict[str, spec_mod.FunctionSpec],
    std: str = "c++17",
    only: list[str] | None = None,
    check_all: bool = False,
    check_nan: bool = False,
    show_env: bool = False,
    ir_text: str = "",
    emit_lean: Path | None = None,
    use_lean_kernel: bool = False,
    out_stream=None,
) -> int:
    out = out_stream or sys.stdout
    target = TargetInfo.from_layout(module.layout)
    lang = LanguageModel(std=std)
    env = Environment(target=target, language=lang)

    if show_env:
        out.write("── environment ──\n")
        for line in env.describe():
            out.write(f"  {line}\n")

    verifier = Verifier(module=module, env=env, specs=specs_map, check_nan=check_nan)
    all_lock_edges: list[tuple[str, str]] = []
    all_trusted: set[str] = set()
    all_unverified: set[str] = set()
    all_stdlib: set[str] = set()
    proved_func_vcs: list[tuple[Func, list[Obligation]]] = []
    any_failed = False
    checked_count = 0

    for mname, func in module.functions.items():
        if not _is_user_function(func, module.source_name) and not (only and (func.demangled in only or mname in only)):
            continue
        if only and func.demangled not in only and mname not in only:
            continue

        file_spec = specs_map.get(mname) or specs_map.get(func.demangled)
        src_spec = spec_mod.parse_contract_annotations(
            func.annotations, func.demangled, [(str(p.ty), p.name) for p in func.params]
        )
        merged = spec_mod.merge_specs(file_spec, src_spec)
        if not check_all and merged is None and not only:
            continue

        checked_count += 1
        out.write(f"\n── function {func.demangled} [{mname}] ──\n")
        if src_spec and file_spec:
            out.write("  contracts from: specification file + source\n")
        elif src_spec:
            out.write("  contracts from: source\n")
        elif file_spec:
            out.write("  contracts from: specification file\n")

        try:
            verifier.verify_function(func, merged)
        except UnsupportedConstruct as e:
            out.write(f"  [unsupported] {e}\n")
            any_failed = True
            continue

        all_lock_edges.extend(verifier.lock_edges)
        all_trusted.update(verifier.trusted_externs)
        all_unverified.update(verifier.unverified_externs)
        all_stdlib.update(verifier.used_stdlib)

        proved_n = 0
        refuted_n = 0
        unknown_n = 0
        failures: list[tuple[Obligation, str, dict[str, str]]] = []
        for ob in verifier.obligations:
            status, ce = _solve_obligation(ob)
            if status == "proved":
                proved_n += 1
            elif status == "refuted":
                refuted_n += 1
                failures.append((ob, status, ce))
            else:
                unknown_n += 1
                failures.append((ob, status, ce))

        out.write(f"  verification conditions: {len(verifier.obligations)} (proved {proved_n} / refuted {refuted_n} / unknown {unknown_n})\n")
        for ob, status, ce in failures:
            loc_str = f" at {ob.loc[0]}:{ob.loc[1]}" if ob.loc else ""
            out.write(f"  [{ 'counterexample' if status == 'refuted' else 'unknown' }] {ob.kind}{loc_str}\n")
            out.write(f"         {ob.message}\n")
            if ce:
                ce_str = ", ".join(f"{k} = {v}" for k, v in sorted(ce.items()))
                out.write(f"         counterexample: {ce_str}\n")

        if refuted_n > 0 or unknown_n > 0:
            out.write("  → not proved\n")
            any_failed = True
        else:
            if verifier.total_correctness:
                out.write("  → proved: no undefined behaviour, always terminates, postconditions hold (total correctness)\n")
            elif verifier.bounded_loops > 0:
                out.write("  → proved: no undefined behaviour, postconditions hold (bounded loop check)\n")
            else:
                out.write("  → proved: no undefined behaviour, postconditions hold (partial correctness)\n")
            proved_func_vcs.append((func, list(verifier.obligations)))

    cyc = _find_lock_cycle(all_lock_edges)
    if cyc:
        out.write("\n── lock acquisition order ──\n")
        out.write("  [counterexample] deadlock: the acquisition order has a cycle\n")
        out.write(f"         {' → '.join(cyc)}\n")
        any_failed = True

    if all_trusted:
        out.write(f"\nContracts on functions without a body are assumed, not verified (trust boundary): {', '.join(sorted(all_trusted))}\n")
    if all_stdlib:
        out.write(f"Standard library contracts applied: {', '.join(sorted(all_stdlib))}\n")

    if checked_count == 0 and not any_failed:
        out.write("pathb-proof: no functions with contracts (use --all to check all functions for UB)\n")

    if not any_failed and (emit_lean is not None or use_lean_kernel) and proved_func_vcs:
        lean_src, lean_n, total_n = lean_kernel.emit_lean_proofs(proved_func_vcs, module.source_name or "module")
        if emit_lean is not None:
            emit_lean.write_text(lean_src, encoding="utf-8")
            out.write(f"Lean 4 proof certificate written to {emit_lean} ({lean_n}/{total_n} VCs in Lean omega/decide fragment)\n")
        if use_lean_kernel:
            ok, msg = lean_kernel.check_with_lean_kernel(ir_text, lean_src)
            if not ok:
                out.write(f"[lean-kernel] FAILED: {msg}\n")
                return 1
            out.write(f"Lean 4 kernel: verified {lean_n}/{total_n} VCs (NfcxxIR); {msg}\n")

    return 1 if any_failed else 0


def main(argv: list[str] | None = None) -> int:
    ap = argparse.ArgumentParser(description="Path B C++ theorem prover (proof_cpp equivalent)")
    ap.add_argument("source", help="C++ source file (or Path B IR file with --ir-file)")
    ap.add_argument("--std", default="c++17", help="C++ standard (default: c++17)")
    ap.add_argument("--spec", help="Path to .proof specification file")
    ap.add_argument("--only", help="Comma-separated list of function names to verify")
    ap.add_argument("--all", dest="check_all", action="store_true", help="Also verify functions without contracts for UB")
    ap.add_argument("--check-nan", action="store_true", help="Check all floating-point operations for NaN/Inf")
    ap.add_argument("--env", dest="show_env", action="store_true", help="Print target environment and language model")
    ap.add_argument("--ir-file", action="store_true", help="Input is already a Path B IR file")
    ap.add_argument("--no-contract-header", action="store_true", help="Do not auto-include lib/proof_cpp_contract.h")
    ap.add_argument("--emit-lean", help="Write Lean 4 proof certificate to FILE")
    ap.add_argument("--lean-kernel", action="store_true", help="Verify proved VCs and IR using nfcxx's Lean 4 kernel")
    args, extra = ap.parse_known_args(argv)

    src = Path(args.source)
    if args.ir_file:
        ir_text = src.read_text(encoding="utf-8")
    else:
        ir_text = _emit_pathb_ir(src, args.std, extra, not args.no_contract_header)

    module = parse_module(ir_text)

    specs_map: dict[str, spec_mod.FunctionSpec] = {}
    spec_path = Path(args.spec) if args.spec else src.with_suffix(".proof")
    if spec_path.exists():
        for fs in spec_mod.parse_spec_file(spec_path.read_text(encoding="utf-8")):
            specs_map[fs.name] = fs

    only = [x.strip() for x in args.only.split(",") if x.strip()] if args.only else None
    return verify_module(
        module,
        specs_map,
        std=args.std,
        only=only,
        check_all=args.check_all,
        check_nan=args.check_nan,
        show_env=args.show_env,
        ir_text=ir_text,
        emit_lean=Path(args.emit_lean) if args.emit_lean else None,
        use_lean_kernel=args.lean_kernel,
    )


if __name__ == "__main__":
    raise SystemExit(main())
