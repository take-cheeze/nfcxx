"""Symbolic execution and Z3 verification condition generator for Path B IR."""

from __future__ import annotations

import copy
from dataclasses import dataclass, field
from typing import Any

import z3

from . import spec as spec_mod
from . import stdlib
from .ir_parse import FnDecl, Func, GlobalVar, Module, demangle
from .sexp import Atom, Str, Sym
from .target import Environment
from .types import (
    ArrayType,
    BoolType,
    FloatType,
    IntType,
    OpaqueType,
    PtrType,
    StructType,
    Type,
    UnionType,
    VoidType,
    parse_type,
    type_size,
)

SPEC_BV_WIDTH = 128

_EH_SLOTS_STRUCTS = {"__C8", "__C2", "__C7"}
_EH_GLOBALS = {"__curr_eh_stack_entry", "__eh_curr_region"}


class UnsupportedConstruct(Exception):
    pass


@dataclass
class Obligation:
    kind: str
    message: str
    condition: z3.BoolRef
    path_cond: list[z3.BoolRef]
    loc: tuple[str, int] | None = None
    stmt_text: str = ""
    watched: dict[str, z3.ExprRef] = field(default_factory=dict)
    detail: str = ""


@dataclass
class PtrMeta:
    base_id: str
    offset: z3.BitVecRef | None = None
    elem_size: int = 1
    array_count: int | None = None
    is_local: bool = False
    is_heap: bool = False
    nonnull: bool = False
    derived_from: tuple[str, int] | None = None


@dataclass
class ResourceInfo:
    label: str
    qualifier: str = ""
    alive: bool = True
    loc: tuple[str, int] | None = None


@dataclass
class State:
    path_cond: list[z3.BoolRef] = field(default_factory=list)
    regs: dict[str, tuple[Type, z3.ExprRef]] = field(default_factory=dict)
    slots: dict[str, tuple[Type, z3.ExprRef]] = field(default_factory=dict)
    slot_init: set[str] = field(default_factory=set)
    slot_alive: set[str] = field(default_factory=set)
    globals_val: dict[str, tuple[Type, z3.ExprRef]] = field(default_factory=dict)
    ptr_meta: dict[int, PtrMeta] = field(default_factory=dict)  # keyed by id(z3_expr) or base lookup
    addr_meta: dict[str, PtrMeta] = field(default_factory=dict)  # keyed by reg/slot/global key
    mem_arrays: dict[str, tuple[int, z3.ExprRef]] = field(default_factory=dict)  # base_id -> (elem_bits, Array)
    scalar_mem: dict[str, z3.ExprRef] = field(default_factory=dict)  # base_id -> single pointee value
    locks: list[str] = field(default_factory=list)
    lock_order_edges: list[tuple[str, str]] = field(default_factory=list)
    resources: dict[str, ResourceInfo] = field(default_factory=dict)  # heap_id -> ResourceInfo
    owns: dict[str, tuple[str, str]] = field(default_factory=dict)  # guard_base_id -> (kind: "lock"|"heap", target_id)
    engaged: dict[str, z3.BoolRef] = field(default_factory=dict)  # obj_base_id -> Bool
    sizes: dict[str, z3.BitVecRef] = field(default_factory=dict)  # obj_base_id -> BitVec(64)
    generations: dict[str, int] = field(default_factory=dict)  # obj_base_id -> int
    derived_refs: dict[str, tuple[str, int]] = field(default_factory=dict)  # ref_key -> (container_base_id, gen)
    returned: bool = False
    broken: bool = False
    continued: bool = False
    loc: tuple[str, int] | None = None

    def clone(self) -> "State":
        return State(
            path_cond=list(self.path_cond),
            regs=dict(self.regs),
            slots=dict(self.slots),
            slot_init=set(self.slot_init),
            slot_alive=set(self.slot_alive),
            globals_val=dict(self.globals_val),
            ptr_meta=dict(self.ptr_meta),
            addr_meta=dict(self.addr_meta),
            mem_arrays=dict(self.mem_arrays),
            scalar_mem=dict(self.scalar_mem),
            locks=list(self.locks),
            lock_order_edges=list(self.lock_order_edges),
            resources={k: copy.copy(v) for k, v in self.resources.items()},
            owns=dict(self.owns),
            engaged=dict(self.engaged),
            sizes=dict(self.sizes),
            generations=dict(self.generations),
            derived_refs=dict(self.derived_refs),
            returned=self.returned,
            broken=self.broken,
            continued=self.continued,
            loc=self.loc,
        )


class Verifier:
    def __init__(
        self,
        module: Module,
        env: Environment,
        specs: dict[str, spec_mod.FunctionSpec],
        check_nan: bool = False,
        default_unroll: int = 4,
    ):
        self.module = module
        self.env = env
        self.specs = specs
        self.check_nan = check_nan
        self.default_unroll = default_unroll
        self.ptr_width = env.target.pointer_width
        self._fresh_counter = 0
        self.obligations: list[Obligation] = []
        self.lock_edges: list[tuple[str, str]] = []
        self.trusted_externs: set[str] = set()
        self.unverified_externs: set[str] = set()
        self.used_stdlib: set[str] = set()
        self.bounded_loops: int = 0
        self.loop_invariants_checked: int = 0
        self.total_correctness: bool = False

    def _fresh(self, prefix: str, ty: Type) -> z3.ExprRef:
        self._fresh_counter += 1
        name = f"{prefix}_{self._fresh_counter}"
        if isinstance(ty, BoolType):
            return z3.Bool(name)
        if isinstance(ty, IntType):
            return z3.BitVec(name, ty.width)
        if isinstance(ty, FloatType):
            if ty.width == 32:
                return z3.FP(name, z3.Float32())
            return z3.FP(name, z3.Float64())
        if isinstance(ty, PtrType):
            return z3.BitVec(name, self.ptr_width)
        return z3.BitVec(name, self.ptr_width)

    def _fresh_bv(self, prefix: str, width: int) -> z3.BitVecRef:
        self._fresh_counter += 1
        return z3.BitVec(f"{prefix}_{self._fresh_counter}", width)

    def _fresh_bool(self, prefix: str) -> z3.BoolRef:
        self._fresh_counter += 1
        return z3.Bool(f"{prefix}_{self._fresh_counter}")

    def _base_addr_bv(self, base_id: str) -> z3.BitVecRef:
        # Deterministic non-zero symbolic address per base_id.
        return z3.BitVec(f"addr_{base_id}", self.ptr_width)

    def _is_eh_slot(self, name: str, slot_ty: Type | None) -> bool:
        if isinstance(slot_ty, StructType) and slot_ty.name in _EH_SLOTS_STRUCTS:
            return True
        return False

    def _is_eh_stmt(self, stmt: list) -> bool:
        txt = repr(stmt)
        if "__curr_eh_stack_entry" in txt or "__eh_curr_region" in txt:
            return True
        return False

    def _guarded_by_map(self) -> dict[str, str]:
        out: dict[str, str] = {}
        for gname, gv in self.module.globals.items():
            for ann in gv.annotations:
                if ann.startswith("guarded_by:"):
                    out[gname] = ann.split(":", 1)[1].strip()
        return out

    def _find_spec(self, mangled: str) -> tuple[spec_mod.FunctionSpec | None, stdlib.StdEntry | None]:
        dm = demangle(mangled)
        file_spec = self.specs.get(mangled) or self.specs.get(dm)
        fn = self.module.functions.get(mangled)
        decl = self.module.fn_decls.get(mangled)
        anns = fn.annotations if fn else (decl.annotations if decl else [])
        params = [(str(p.ty), p.name) for p in fn.params] if fn else []
        src_spec = spec_mod.parse_contract_annotations(anns, dm, params) if anns else None
        merged = spec_mod.merge_specs(file_spec, src_spec)
        if merged is not None:
            return merged, None
        std = stdlib.lookup(mangled)
        if std is not None:
            return std[0], std[1]
        return None, None

    def _is_noexcept(self, func: Func, spec: spec_mod.FunctionSpec | None) -> bool:
        if func.is_noexcept:
            return True
        if spec is not None:
            for c in spec.of_kind("throws"):
                if isinstance(c.expr, spec_mod.Ref) and c.expr.name == "false":
                    return True
        return False

    def verify_function(self, func: Func, spec: spec_mod.FunctionSpec | None) -> None:
        self.obligations = []
        self.bounded_loops = 0
        self.loop_invariants_checked = 0
        self._guarded_by = self._guarded_by_map()
        self._cur_func = func
        self._cur_spec = spec
        self._cur_noexcept = self._is_noexcept(func, spec)

        state = State()
        watched: dict[str, z3.ExprRef] = {}

        for idx, p in enumerate(func.params):
            val = z3.BitVec(p.name, p.ty.width) if isinstance(p.ty, IntType) else (
                z3.Bool(p.name) if isinstance(p.ty, BoolType) else (
                    z3.FP(p.name, z3.Float32() if p.ty.width == 32 else z3.Float64()) if isinstance(p.ty, FloatType)
                    else z3.BitVec(p.name, self.ptr_width)
                )
            )
            state.regs[p.reg] = (p.ty, val)
            watched[p.name] = val
            if isinstance(p.ty, PtrType):
                meta = PtrMeta(base_id=f"param:{p.name}", offset=z3.BitVecVal(0, self.ptr_width), nonnull=p.is_nonnull)
                state.addr_meta[f"reg:{p.reg}"] = meta
                if p.is_nonnull:
                    state.path_cond.append(val != z3.BitVecVal(0, self.ptr_width))
                # Track optional/container state on reference/pointer parameters
                state.engaged[meta.base_id] = z3.Bool(f"{p.name}.engaged")
                watched[f"{p.name}.engaged"] = state.engaged[meta.base_id]
                sz = z3.BitVec(f"{p.name}.size", 64)
                state.sizes[meta.base_id] = sz
                watched[f"{p.name}.size"] = sz

        for sname, slot in func.slots.items():
            if self._is_eh_slot(sname, slot.ty):
                continue
            state.slot_alive.add(sname)
            if isinstance(slot.ty, StructType):
                bid = f"slot:{sname}"
                if bid not in state.engaged:
                    state.engaged[bid] = z3.Bool(f"{sname}.engaged")
                if bid not in state.sizes:
                    state.sizes[bid] = z3.BitVec(f"{sname}.size", 64)
            if isinstance(slot.ty, ArrayType) and slot.ty.count is not None:
                elem_w = 64
                if isinstance(slot.ty.element, IntType):
                    elem_w = slot.ty.element.width
                elif isinstance(slot.ty.element, FloatType):
                    elem_w = slot.ty.element.width
                arr = z3.Array(f"arr_{sname}", z3.BitVecSort(self.ptr_width), z3.BitVecSort(elem_w))
                state.mem_arrays[f"slot:{sname}"] = (elem_w, arr)

        self._watched = watched

        # Assume requires / assume clauses
        if spec is not None:
            for cl in spec.of_kind("assume") + spec.of_kind("requires"):
                cond = self._eval_spec_bool(cl.expr, state, func)
                state.path_cond.append(cond)

        # Capture entry decreases measure for recursive calls
        self._entry_decreases: list[tuple[spec_mod.Clause, z3.ExprRef]] = []
        if spec is not None:
            for cl in spec.of_kind("decreases"):
                if cl.label is None:
                    self._entry_decreases.append((cl, self._eval_spec_int(cl.expr, state, func)))

        self._loop_counter = 0
        out_states = self._exec_stmts(func.body, state)

        # Check end-of-function obligations (unreleased locks, leaked resources) on returning paths
        for st in out_states:
            self._check_exit_state(st)
            self.lock_edges.extend(st.lock_order_edges)

        # Determine total correctness
        has_decreases = spec is not None and len(spec.of_kind("decreases")) > 0
        self.total_correctness = has_decreases and self.bounded_loops == 0

    def _check_exit_state(self, st: State) -> None:
        if st.locks:
            for lk in st.locks:
                self.obligations.append(
                    Obligation(
                        kind="lock leak",
                        message=f"forgotten lock release: `{lk}` is still held on leaving the function",
                        condition=z3.BoolVal(False),
                        path_cond=list(st.path_cond),
                        loc=st.loc,
                        watched=dict(self._watched),
                    )
                )
        for hid, res in st.resources.items():
            if res.alive:
                self.obligations.append(
                    Obligation(
                        kind="resource leak",
                        message=f"forgotten release of storage: {res.label}",
                        condition=z3.BoolVal(False),
                        path_cond=list(st.path_cond),
                        loc=st.loc,
                        watched=dict(self._watched),
                    )
                )

    def _add_ob(self, kind: str, msg: str, cond: z3.BoolRef, st: State, detail: str = "") -> None:
        self.obligations.append(
            Obligation(
                kind=kind,
                message=msg,
                condition=cond,
                path_cond=list(st.path_cond),
                loc=st.loc,
                detail=detail,
                watched=dict(self._watched),
            )
        )

    def _exec_stmts(self, stmts: list, state: State) -> list[State]:
        states = [state]
        for stmt in stmts:
            next_states: list[State] = []
            for st in states:
                if st.returned or st.broken or st.continued:
                    next_states.append(st)
                    continue
                next_states.extend(self._exec_stmt(stmt, st))
            states = next_states
            if not states:
                break
        return states

    def _exec_stmt(self, stmt: Any, st: State) -> list[State]:
        if not isinstance(stmt, list) or not stmt:
            return [st]
        if self._is_eh_stmt(stmt):
            return [st]
        tag = str(stmt[0])

        if tag == "loc" and len(stmt) >= 3:
            fname = stmt[1].value if isinstance(stmt[1], Str) else str(stmt[1])
            line = int(str(stmt[2]))
            st.loc = (fname, line)
            return [st]

        if tag in ("likely", "unlikely", "label"):
            return [st]

        if tag == "decl" and len(stmt) >= 2:
            if isinstance(stmt[1], Sym) and stmt[1].sigil == "$":
                st.slot_alive.add(stmt[1].name)
            return [st]

        if tag == "scope-end" and len(stmt) >= 2:
            if isinstance(stmt[1], Sym) and stmt[1].sigil == "$":
                sname = stmt[1].name
                st.slot_alive.discard(sname)
                # Trigger RAII destructor ownership release if any
                bid = f"slot:{sname}"
                if bid in st.owns:
                    okind, target = st.owns.pop(bid)
                    if okind == "lock" and target in st.locks:
                        st.locks.remove(target)
                    elif okind == "heap" and target in st.resources:
                        st.resources[target].alive = False
            return [st]

        if tag == "block":
            return self._exec_stmts(stmt[1:], st)

        if tag == "let" and len(stmt) >= 4:
            reg = str(stmt[1])
            ty = parse_type(stmt[2], self.module.layout)
            val, meta = self._eval_rval(stmt[3], ty, st)
            st.regs[reg] = (ty, val)
            if meta is not None:
                st.addr_meta[f"reg:{reg}"] = meta
            return [st]

        if tag == "set" and len(stmt) >= 3:
            reg = str(stmt[1])
            ty = st.regs[reg][0] if reg in st.regs else IntType(True, 32)
            val, meta = self._eval_op(stmt[2], st)
            st.regs[reg] = (ty, val)
            if meta is not None:
                st.addr_meta[f"reg:{reg}"] = meta
            return [st]

        if tag == "store" and len(stmt) >= 4:
            ty = parse_type(stmt[1], self.module.layout)
            addr_op = stmt[2]
            val, val_meta = self._eval_op(stmt[3], st)
            self._do_store(ty, addr_op, val, val_meta, st)
            return [st]

        if tag == "copy" and len(stmt) >= 4:
            # (copy BYTES DST SRC)
            dst = stmt[2]
            src = stmt[3]
            if isinstance(dst, Sym) and dst.sigil == "$":
                st.slot_init.add(dst.name)
            return [st]

        if tag == "eval" and len(stmt) >= 2:
            self._eval_rval(stmt[1], VoidType(), st)
            return [st]

        if tag == "bounds" and len(stmt) >= 3:
            idx_val, _ = self._eval_op(stmt[1], st)
            cnt_val, _ = self._eval_op(stmt[2], st)
            if isinstance(idx_val, z3.BitVecRef) and isinstance(cnt_val, z3.BitVecRef):
                w = max(idx_val.size(), cnt_val.size(), 64)
                idx_w = z3.SignExt(w - idx_val.size(), idx_val) if idx_val.size() < w else idx_val
                cnt_w = z3.ZeroExt(w - cnt_val.size(), cnt_val) if cnt_val.size() < w else cnt_val
                cond = z3.And(idx_w >= 0, idx_w < cnt_w)
                self._add_ob("undefined behaviour: out-of-bounds access", "array index out of bounds", cond, st)
            return [st]

        if tag == "nonnull" and len(stmt) >= 2:
            ptr_val, meta = self._eval_op(stmt[1], st)
            if isinstance(ptr_val, z3.BitVecRef):
                self._add_ob(
                    "undefined behaviour: dereference of a null pointer",
                    "pointer may be null",
                    ptr_val != z3.BitVecVal(0, ptr_val.size()),
                    st,
                )
            if meta is not None:
                self._check_ptr_alive(meta, "dereference", st)
                if meta.derived_from is not None:
                    cbase, gen = meta.derived_from
                    if st.generations.get(cbase, 0) != gen:
                        self._add_ob(
                            "undefined behaviour: use of invalidated reference",
                            "reference/iterator used after container modification",
                            z3.BoolVal(False),
                            st,
                        )
            return [st]

        if tag == "if" and len(stmt) >= 3:
            cond_val, _ = self._eval_op(stmt[1], st)
            cond_bool = self._to_bool(cond_val)
            then_stmts = stmt[2][1:] if isinstance(stmt[2], list) and stmt[2] and str(stmt[2][0]) == "then" else []
            else_stmts = (
                stmt[3][1:]
                if len(stmt) >= 4 and isinstance(stmt[3], list) and stmt[3] and str(stmt[3][0]) == "else"
                else []
            )
            st_then = st.clone()
            st_then.path_cond.append(cond_bool)
            out_then = self._exec_stmts(then_stmts, st_then)

            st_else = st.clone()
            st_else.path_cond.append(z3.Not(cond_bool))
            out_else = self._exec_stmts(else_stmts, st_else)
            return out_then + out_else

        if tag == "loop":
            return self._exec_loop(stmt, st)

        if tag == "break":
            st.broken = True
            return [st]

        if tag == "continue":
            st.continued = True
            return [st]

        if tag == "return":
            ret_val = None
            ret_meta = None
            if len(stmt) >= 2:
                ret_val, ret_meta = self._eval_op(stmt[1], st)
                if ret_meta is not None and ret_meta.is_local:
                    self._add_ob(
                        "undefined behaviour: returning a pointer to an object whose lifetime ends",
                        f"returning pointer to local `{ret_meta.base_id.removeprefix('slot:')}`",
                        z3.BoolVal(False),
                        st,
                    )
                if ret_meta is not None and ret_meta.is_heap and ret_meta.base_id in st.resources:
                    # Handing ownership back to caller
                    st.resources[ret_meta.base_id].alive = False
            if self._cur_spec is not None:
                for cl in self._cur_spec.of_kind("ensures"):
                    cond = self._eval_spec_bool(cl.expr, st, self._cur_func, result_val=ret_val, result_name=cl.result_name)
                    self._add_ob("postcondition", f"postcondition `{cl.source}`", cond, st)
            st.returned = True
            return [st]

        if tag == "unreachable":
            msg = "control reaches end of non-void function" if len(stmt) >= 2 and str(stmt[1]) == "missing-return" else "reaching unreachable code"
            self._add_ob("undefined behaviour: unreachable", msg, z3.BoolVal(False), st)
            st.returned = True
            return [st]

        if tag == "switch" and len(stmt) >= 3:
            # Best-effort switch: split on case/default arms
            return self._exec_switch(stmt, st)

        if tag == "goto":
            return [st]

        return [st]

    def _exec_switch(self, stmt: list, st: State) -> list[State]:
        sel_val, _ = self._eval_op(stmt[1], st)
        body_form = stmt[2]
        body_stmts = body_form[1:] if isinstance(body_form, list) and body_form and str(body_form[0]) == "body" else []
        arms: list[tuple[list[z3.BoolRef], list]] = []
        cur_conds: list[z3.BoolRef] = []
        cur_stmts: list = []
        is_default = False
        for s in body_stmts:
            if isinstance(s, list) and s and str(s[0]) == "case":
                if cur_stmts:
                    arms.append((cur_conds, cur_stmts))
                    cur_conds = []
                    cur_stmts = []
                cval, _ = self._eval_op(s[1], st)
                if isinstance(sel_val, z3.BitVecRef) and isinstance(cval, z3.BitVecRef):
                    cur_conds.append(sel_val == cval)
            elif isinstance(s, list) and s and str(s[0]) == "default":
                if cur_stmts:
                    arms.append((cur_conds, cur_stmts))
                    cur_conds = []
                    cur_stmts = []
                is_default = True
            else:
                cur_stmts.append(s)
        if cur_stmts or cur_conds:
            arms.append((cur_conds, cur_stmts))
        if not arms:
            return [st]
        out: list[State] = []
        all_case_conds: list[z3.BoolRef] = []
        for conds, arm_stmts in arms:
            all_case_conds.extend(conds)
            arm_st = st.clone()
            if conds:
                arm_st.path_cond.append(z3.Or(*conds) if len(conds) > 1 else conds[0])
            elif is_default and all_case_conds:
                arm_st.path_cond.append(z3.Not(z3.Or(*all_case_conds)))
            res = self._exec_stmts(arm_stmts, arm_st)
            for r in res:
                r.broken = False
            out.extend(res)
        return out

    def _exec_loop(self, stmt: list, st: State) -> list[State]:
        self._loop_counter += 1
        loop_idx = self._loop_counter
        body_stmts: list = []
        step_stmts: list = []
        for sub in stmt[1:]:
            if isinstance(sub, list) and sub:
                if str(sub[0]) == "body":
                    body_stmts = sub[1:]
                elif str(sub[0]) == "step":
                    step_stmts = sub[1:]

        invs = self._cur_spec.invariants_for(loop_idx) if self._cur_spec else []
        decs = self._cur_spec.decreases_for(loop_idx) if self._cur_spec else []
        unroll_n = self._cur_spec.unroll if (self._cur_spec and self._cur_spec.unroll is not None) else None

        if invs:
            self.loop_invariants_checked += 1
            # 1. Base case: invariants hold on entry
            for inv in invs:
                cond = self._eval_spec_bool(inv.expr, st, self._cur_func)
                self._add_ob("loop invariant (base)", f"loop invariant `{inv.source}` on entry", cond, st)

            # Extract loop condition if body starts with prefix lets + (if C (then) (else (break)))
            prefix_stmts, cond_expr, rest_body = self._split_loop_cond(body_stmts)

            # 2. Inductive step: havoc modified slots/globals
            mod_slots, mod_globals = self._collect_modified(body_stmts + step_stmts)
            step_st = st.clone()
            self._havoc_modified(step_st, mod_slots, mod_globals)
            for inv in invs:
                step_st.path_cond.append(self._eval_spec_bool(inv.expr, step_st, self._cur_func))

            if cond_expr is not None:
                for ps in self._exec_stmts(prefix_stmts, step_st):
                    cval, _ = self._eval_op(cond_expr, ps)
                    ps.path_cond.append(self._to_bool(cval))
                    step_st = ps

            dec_before = [(d, self._eval_spec_int(d.expr, step_st, self._cur_func)) for d in decs]
            for d, mb in dec_before:
                self._add_ob("termination (lower bound)", f"measure `{d.source}` >= 0", mb >= 0, step_st)

            after_body = self._exec_stmts(rest_body, step_st)
            for ab in after_body:
                if ab.returned or ab.broken:
                    continue
                ab.continued = False
                after_step = self._exec_stmts(step_stmts, ab)
                for ast_st in after_step:
                    if ast_st.returned or ast_st.broken:
                        continue
                    for inv in invs:
                        icond = self._eval_spec_bool(inv.expr, ast_st, self._cur_func)
                        self._add_ob("loop invariant (preservation)", f"loop invariant `{inv.source}` preserved", icond, ast_st)
                    for d, mb in dec_before:
                        ma = self._eval_spec_int(d.expr, ast_st, self._cur_func)
                        self._add_ob("termination (decreases)", f"measure `{d.source}` decreases", ma < mb, ast_st)

            # 3. Post-loop state
            exit_st = st.clone()
            self._havoc_modified(exit_st, mod_slots, mod_globals)
            for inv in invs:
                exit_st.path_cond.append(self._eval_spec_bool(inv.expr, exit_st, self._cur_func))
            if cond_expr is not None:
                for ps in self._exec_stmts(prefix_stmts, exit_st):
                    cval, _ = self._eval_op(cond_expr, ps)
                    ps.path_cond.append(z3.Not(self._to_bool(cval)))
                    exit_st = ps
            return [exit_st]

        # Bounded unroll
        self.bounded_loops += 1
        limit = unroll_n if unroll_n is not None else self.default_unroll
        active = [st]
        exited: list[State] = []
        for _ in range(limit):
            next_active: list[State] = []
            for cur in active:
                after_b = self._exec_stmts(body_stmts, cur)
                for ab in after_b:
                    if ab.returned:
                        exited.append(ab)
                    elif ab.broken:
                        ab.broken = False
                        exited.append(ab)
                    else:
                        ab.continued = False
                        after_s = self._exec_stmts(step_stmts, ab)
                        for s_st in after_s:
                            if s_st.returned:
                                exited.append(s_st)
                            elif s_st.broken:
                                s_st.broken = False
                                exited.append(s_st)
                            else:
                                s_st.continued = False
                                next_active.append(s_st)
            active = next_active
            if not active:
                break
        # Remaining active states after unroll limit: conservatively exit
        exited.extend(active)
        return exited

    def _split_loop_cond(self, body_stmts: list) -> tuple[list, Any | None, list]:
        # Find the first top-level `(if C (then) (else (break)))` after optional prefix `loc`/`let`s
        for j, s in enumerate(body_stmts):
            if isinstance(s, list) and len(s) >= 4 and str(s[0]) == "if":
                then_b = s[2]
                else_b = s[3]
                if (
                    isinstance(then_b, list)
                    and len(then_b) == 1
                    and str(then_b[0]) == "then"
                    and isinstance(else_b, list)
                    and len(else_b) == 2
                    and str(else_b[0]) == "else"
                    and isinstance(else_b[1], list)
                    and else_b[1]
                    and str(else_b[1][0]) == "break"
                ):
                    return body_stmts[:j], s[1], body_stmts[j + 1 :]
            elif isinstance(s, list) and s and str(s[0]) not in ("loc", "likely", "unlikely", "let"):
                break
        return [], None, body_stmts

    def _collect_modified(self, stmts: list) -> tuple[set[str], set[str]]:
        slots: set[str] = set()
        globs: set[str] = set()

        def walk(node: Any) -> None:
            if not isinstance(node, list) or not node:
                return
            tag = str(node[0])
            if tag == "store" and len(node) >= 3:
                if isinstance(node[2], Sym):
                    if node[2].sigil == "$":
                        slots.add(node[2].name)
                    elif node[2].sigil == "@":
                        globs.add(node[2].name)
            for child in node[1:]:
                walk(child)

        for s in stmts:
            walk(s)
        return slots, globs

    def _havoc_modified(self, st: State, mod_slots: set[str], mod_globals: set[str]) -> None:
        for sname in mod_slots:
            if sname in st.slots:
                ty = st.slots[sname][0]
                st.slots[sname] = (ty, self._fresh(f"havoc_{sname}", ty))
        for gname in mod_globals:
            if gname in st.globals_val:
                ty = st.globals_val[gname][0]
                st.globals_val[gname] = (ty, self._fresh(f"havoc_{gname}", ty))

    def _check_ptr_alive(self, meta: PtrMeta, op_name: str, st: State) -> None:
        if meta.base_id.startswith("slot:"):
            sname = meta.base_id.removeprefix("slot:")
            if sname not in st.slot_alive:
                self._add_ob(
                    "undefined behaviour: access to an object whose lifetime has ended",
                    f"{op_name} of `{sname}`, whose lifetime has ended",
                    z3.BoolVal(False),
                    st,
                )
        elif meta.base_id.startswith("heap:"):
            res = st.resources.get(meta.base_id)
            if res is not None and not res.alive:
                self._add_ob(
                    "undefined behaviour: access to freed storage",
                    f"{op_name} of `{res.label}`, already freed",
                    z3.BoolVal(False),
                    st,
                )

    def _do_store(self, ty: Type, addr_op: Any, val: z3.ExprRef, val_meta: PtrMeta | None, st: State) -> None:
        if isinstance(addr_op, Sym):
            if addr_op.sigil == "$":
                sname = addr_op.name
                st.slots[sname] = (ty, val)
                st.slot_init.add(sname)
                if val_meta is not None:
                    st.addr_meta[f"slot:{sname}"] = val_meta
                return
            if addr_op.sigil == "@":
                gname = addr_op.name
                if gname in self._guarded_by:
                    lock_name = self._guarded_by[gname]
                    if lock_name not in st.locks:
                        self._add_ob(
                            "data race: unguarded access to shared data",
                            f"`{gname}` is guarded by `{lock_name}`, but written without holding the lock",
                            z3.BoolVal(False),
                            st,
                        )
                st.globals_val[gname] = (ty, val)
                return
        meta = self._resolve_addr_meta(addr_op, st)
        if meta is not None:
            self._check_ptr_alive(meta, "write", st)
            if meta.base_id in st.mem_arrays and meta.offset is not None:
                elem_w, arr = st.mem_arrays[meta.base_id]
                idx = self._offset_to_index(meta.offset, meta.elem_size)
                if isinstance(val, z3.BitVecRef) and val.size() == elem_w:
                    st.mem_arrays[meta.base_id] = (elem_w, z3.Store(arr, idx, val))
                elif isinstance(val, z3.BitVecRef):
                    v_adj = z3.Extract(elem_w - 1, 0, val) if val.size() > elem_w else z3.SignExt(elem_w - val.size(), val)
                    st.mem_arrays[meta.base_id] = (elem_w, z3.Store(arr, idx, v_adj))
                return
            st.scalar_mem[meta.base_id] = val

    def _offset_to_index(self, off: z3.BitVecRef, elem_size: int) -> z3.BitVecRef:
        if elem_size <= 1:
            return off
        return off / z3.BitVecVal(elem_size, off.size())

    def _resolve_addr_meta(self, op: Any, st: State) -> PtrMeta | None:
        if isinstance(op, Sym):
            if op.sigil == "$":
                return PtrMeta(base_id=f"slot:{op.name}", offset=z3.BitVecVal(0, self.ptr_width), is_local=True)
            if op.sigil == "@":
                return PtrMeta(base_id=f"global:{op.name}", offset=z3.BitVecVal(0, self.ptr_width))
        if isinstance(op, Atom) and str(op) in st.addr_meta:
            pass
        key = f"reg:{op}" if isinstance(op, Atom) else None
        if key and key in st.addr_meta:
            return st.addr_meta[key]
        return None

    def _eval_op(self, op: Any, st: State) -> tuple[z3.ExprRef, PtrMeta | None]:
        if isinstance(op, Atom):
            name = str(op)
            if name in st.regs:
                _, val = st.regs[name]
                return val, st.addr_meta.get(f"reg:{name}")
            if name.lstrip("-").isdigit():
                return z3.BitVecVal(int(name, 0), 64), None
            return z3.BitVecVal(0, 32), None
        if isinstance(op, Sym):
            if op.sigil == "$":
                sname = op.name
                slot = self._cur_func.slots.get(sname)
                cnt = slot.ty.count if (slot and isinstance(slot.ty, ArrayType)) else None
                esz = type_size(slot.ty.element, self.module.layout) if (slot and isinstance(slot.ty, ArrayType)) else 1
                bv = self._base_addr_bv(f"slot:{sname}")
                st.path_cond.append(bv != z3.BitVecVal(0, self.ptr_width))
                return bv, PtrMeta(
                    base_id=f"slot:{sname}",
                    offset=z3.BitVecVal(0, self.ptr_width),
                    elem_size=esz,
                    array_count=cnt,
                    is_local=True,
                    nonnull=True,
                )
            if op.sigil == "@":
                gname = op.name
                bv = self._base_addr_bv(f"global:{gname}")
                st.path_cond.append(bv != z3.BitVecVal(0, self.ptr_width))
                return bv, PtrMeta(
                    base_id=f"global:{gname}", offset=z3.BitVecVal(0, self.ptr_width), nonnull=True
                )
            if op.sigil == "&":
                bv = self._base_addr_bv(f"fn:{op.name}")
                st.path_cond.append(bv != z3.BitVecVal(0, self.ptr_width))
                return bv, None
        if isinstance(op, list) and op:
            tag = str(op[0])
            if tag == "const" and len(op) >= 3:
                ty = parse_type(op[1], self.module.layout)
                val_tok = str(op[2])
                if isinstance(ty, BoolType):
                    return z3.BoolVal(val_tok in ("true", "1")), None
                if isinstance(ty, IntType):
                    return z3.BitVecVal(int(val_tok, 0), ty.width), None
                if isinstance(ty, FloatType):
                    sort = z3.Float32() if ty.width == 32 else z3.Float64()
                    return z3.FPVal(float(val_tok), sort), None
                return z3.BitVecVal(int(val_tok, 0), self.ptr_width), None
            if tag == "null":
                return z3.BitVecVal(0, self.ptr_width), None
        return z3.BitVecVal(0, 32), None

    def _eval_rval(self, expr: Any, ty: Type, st: State) -> tuple[z3.ExprRef, PtrMeta | None]:
        if not isinstance(expr, list) or not expr:
            return self._eval_op(expr, st)
        tag = str(expr[0])

        # Load
        if tag == "load" and len(expr) >= 3:
            lty = parse_type(expr[1], self.module.layout)
            addr_op = expr[2]
            if isinstance(addr_op, Sym):
                if addr_op.sigil == "$":
                    sname = addr_op.name
                    if sname not in st.slot_alive:
                        self._add_ob(
                            "undefined behaviour: access to an object whose lifetime has ended",
                            f"read of `{sname}`, whose lifetime has ended",
                            z3.BoolVal(False),
                            st,
                        )
                    elif sname not in st.slot_init and self.env.language.uninitialized_read_is_ub:
                        if not sname.startswith("tmp"):
                            self._add_ob(
                                "undefined behaviour: reading an indeterminate value",
                                f"read of uninitialized variable `{sname}`",
                                z3.BoolVal(False),
                                st,
                            )
                    if sname in st.slots:
                        return st.slots[sname][1], st.addr_meta.get(f"slot:{sname}")
                    val = self._fresh(f"uninit_{sname}", lty)
                    st.slots[sname] = (lty, val)
                    return val, None
                if addr_op.sigil == "@":
                    gname = addr_op.name
                    if gname in self._guarded_by:
                        lock_name = self._guarded_by[gname]
                        if lock_name not in st.locks:
                            self._add_ob(
                                "data race: unguarded access to shared data",
                                f"`{gname}` is guarded by `{lock_name}`, but read without holding the lock",
                                z3.BoolVal(False),
                                st,
                            )
                    if gname in st.globals_val:
                        return st.globals_val[gname][1], None
                    val = self._fresh(f"glob_{gname}", lty)
                    st.globals_val[gname] = (lty, val)
                    return val, None
            meta = self._resolve_addr_meta(addr_op, st)
            if meta is not None:
                self._check_ptr_alive(meta, "read", st)
                if meta.base_id in st.mem_arrays and meta.offset is not None:
                    _, arr = st.mem_arrays[meta.base_id]
                    idx = self._offset_to_index(meta.offset, meta.elem_size)
                    return z3.Select(arr, idx), None
                if meta.base_id in st.scalar_mem:
                    return st.scalar_mem[meta.base_id], None
            return self._fresh("mem", lty), None

        # Address arithmetic
        if tag == "bitcast" and len(expr) >= 3:
            v, m = self._eval_op(expr[2], st)
            return v, m

        if tag == "offset" and len(expr) >= 3:
            base_v, base_m = self._eval_op(expr[1], st)
            off_n = int(str(expr[2]))
            res_v = base_v + z3.BitVecVal(off_n, self.ptr_width) if isinstance(base_v, z3.BitVecRef) else base_v
            if base_m is not None:
                new_off = (base_m.offset + z3.BitVecVal(off_n, self.ptr_width)) if base_m.offset is not None else z3.BitVecVal(off_n, self.ptr_width)
                return res_v, PtrMeta(
                    base_id=base_m.base_id,
                    offset=new_off,
                    elem_size=base_m.elem_size,
                    array_count=base_m.array_count,
                    is_local=base_m.is_local,
                    is_heap=base_m.is_heap,
                    nonnull=base_m.nonnull,
                )
            return res_v, None

        if tag == "index" and len(expr) >= 4:
            base_v, base_m = self._eval_op(expr[1], st)
            idx_v, _ = self._eval_op(expr[2], st)
            esz = int(str(expr[3])) if str(expr[3]).isdigit() else 1
            if isinstance(idx_v, z3.BitVecRef) and idx_v.size() < self.ptr_width:
                idx_v = z3.SignExt(self.ptr_width - idx_v.size(), idx_v)
            byte_off = idx_v * z3.BitVecVal(esz, self.ptr_width) if isinstance(idx_v, z3.BitVecRef) else z3.BitVecVal(0, self.ptr_width)
            res_v = base_v + byte_off if isinstance(base_v, z3.BitVecRef) else base_v
            if base_m is not None:
                new_off = (base_m.offset + byte_off) if base_m.offset is not None else byte_off
                return res_v, PtrMeta(
                    base_id=base_m.base_id,
                    offset=new_off,
                    elem_size=esz,
                    array_count=base_m.array_count,
                    is_local=base_m.is_local,
                    is_heap=base_m.is_heap,
                    nonnull=base_m.nonnull,
                )
            return res_v, None

        # Integer arithmetic
        if tag in ("wadd", "nadd", "cadd", "wsub", "nsub", "csub", "wmul", "nmul", "cmul") and len(expr) >= 4:
            aty = parse_type(expr[1], self.module.layout)
            a, _ = self._eval_op(expr[2], st)
            b, _ = self._eval_op(expr[3], st)
            if isinstance(a, z3.BitVecRef) and isinstance(b, z3.BitVecRef):
                if tag in ("nadd", "cadd", "nsub", "csub", "nmul", "cmul") and isinstance(aty, IntType) and aty.signed:
                    w2 = aty.width * 2
                    a_ext = z3.SignExt(w2 - a.size(), a)
                    b_ext = z3.SignExt(w2 - b.size(), b)
                    if tag.endswith("add"):
                        exact = a_ext + b_ext
                        op_name = "addition"
                    elif tag.endswith("sub"):
                        exact = a_ext - b_ext
                        op_name = "subtraction"
                    else:
                        exact = a_ext * b_ext
                        op_name = "multiplication"
                    cond = z3.And(exact >= aty.min_value, exact <= aty.max_value)
                    self._add_ob(
                        "undefined behaviour: signed integer overflow",
                        f"overflow in signed integer {op_name} ({aty})",
                        cond,
                        st,
                    )
                if tag.endswith("add"):
                    return a + b, None
                if tag.endswith("sub"):
                    return a - b, None
                return a * b, None

        if tag in ("wneg", "cneg") and len(expr) >= 3:
            aty = parse_type(expr[1], self.module.layout)
            a, _ = self._eval_op(expr[2], st)
            if isinstance(a, z3.BitVecRef) and isinstance(aty, IntType) and aty.signed and aty.width >= self.env.target.int_width:
                self._add_ob(
                    "undefined behaviour: signed integer overflow",
                    f"overflow in signed integer negation ({aty})",
                    a != z3.BitVecVal(aty.min_value, aty.width),
                    st,
                )
            return -a, None

        if tag in ("cdiv", "crem", "udiv", "urem") and len(expr) >= 4:
            aty = parse_type(expr[1], self.module.layout)
            a, _ = self._eval_op(expr[2], st)
            b, _ = self._eval_op(expr[3], st)
            if isinstance(a, z3.BitVecRef) and isinstance(b, z3.BitVecRef):
                self._add_ob("undefined behaviour: division by zero", "divisor may be zero", b != z3.BitVecVal(0, b.size()), st)
                if isinstance(aty, IntType) and aty.signed and tag in ("cdiv", "crem"):
                    not_min_neg1 = z3.Not(z3.And(a == z3.BitVecVal(aty.min_value, aty.width), b == z3.BitVecVal(-1, b.size())))
                    self._add_ob("undefined behaviour: signed division overflow", "INT_MIN / -1 overflow", not_min_neg1, st)
                    return (a / b if tag == "cdiv" else z3.SRem(a, b)), None
                return (z3.UDiv(a, b) if tag in ("udiv", "cdiv") else z3.URem(a, b)), None

        if tag in ("cshl", "cshr", "shl", "shr") and len(expr) >= 4:
            aty = parse_type(expr[1], self.module.layout)
            a, _ = self._eval_op(expr[2], st)
            b, _ = self._eval_op(expr[3], st)
            if isinstance(a, z3.BitVecRef) and isinstance(b, z3.BitVecRef):
                w = a.size()
                b_fit = z3.SignExt(w - b.size(), b) if b.size() < w else z3.Extract(w - 1, 0, b)
                if tag in ("cshl", "cshr"):
                    self._add_ob(
                        "undefined behaviour: invalid shift amount",
                        f"shift count out of range [0, {w - 1}]",
                        z3.And(b_fit >= 0, z3.ULT(b_fit, z3.BitVecVal(w, w))),
                        st,
                    )
                if tag == "cshl" and isinstance(aty, IntType) and aty.signed:
                    if self.env.language.left_shift_of_negative_is_ub:
                        self._add_ob("undefined behaviour: left shift of negative value", "left operand of << is negative", a >= 0, st)
                    if self.env.language.left_shift_overflow_is_ub:
                        w2 = w * 2
                        a2 = z3.SignExt(w, a)
                        b2 = z3.ZeroExt(w, b_fit)
                        shifted = a2 << b2
                        self._add_ob(
                            "undefined behaviour: left shift overflow",
                            "signed left shift overflows target type",
                            z3.And(shifted >= aty.min_value, shifted <= aty.max_value),
                            st,
                        )
                if tag in ("cshl", "shl"):
                    return a << b_fit, None
                if isinstance(aty, IntType) and aty.signed:
                    return a >> b_fit, None
                return z3.LShR(a, b_fit), None

        if tag in ("and", "or", "xor") and len(expr) >= 4:
            a, _ = self._eval_op(expr[2], st)
            b, _ = self._eval_op(expr[3], st)
            if tag == "and":
                return (z3.And(a, b) if z3.is_bool(a) else a & b), None
            if tag == "or":
                return (z3.Or(a, b) if z3.is_bool(a) else a | b), None
            return (z3.Xor(a, b) if z3.is_bool(a) else a ^ b), None

        if tag == "not" and len(expr) >= 3:
            a, _ = self._eval_op(expr[2], st)
            return (z3.Not(a) if z3.is_bool(a) else ~a), None

        # Comparisons
        if tag in ("eq", "eq.s", "eq.u", "ne", "ne.s", "ne.u", "lt.s", "lt.u", "le.s", "le.u", "gt.s", "gt.u", "ge.s", "ge.u") and len(expr) >= 4:
            a, _ = self._eval_op(expr[2], st)
            b, _ = self._eval_op(expr[3], st)
            if tag.startswith("eq"):
                return a == b, None
            if tag.startswith("ne"):
                return a != b, None
            if tag == "lt.s":
                return a < b, None
            if tag == "lt.u":
                return z3.ULT(a, b), None
            if tag == "le.s":
                return a <= b, None
            if tag == "le.u":
                return z3.ULE(a, b), None
            if tag == "gt.s":
                return a > b, None
            if tag == "gt.u":
                return z3.UGT(a, b), None
            if tag == "ge.s":
                return a >= b, None
            return z3.UGE(a, b), None

        # Floating point
        if tag in ("fadd", "fsub", "fmul", "fdiv") and len(expr) >= 4:
            a, _ = self._eval_op(expr[2], st)
            b, _ = self._eval_op(expr[3], st)
            rm = z3.RNE()
            if tag == "fadd":
                res = z3.fpAdd(rm, a, b)
            elif tag == "fsub":
                res = z3.fpSub(rm, a, b)
            elif tag == "fmul":
                res = z3.fpMul(rm, a, b)
            else:
                res = z3.fpDiv(rm, a, b)
            if self.check_nan:
                self._add_ob("floating point: NaN", "floating point operation may produce NaN", z3.Not(z3.fpIsNaN(res)), st)
                self._add_ob("floating point: infinity", "floating point operation may produce infinity", z3.Not(z3.fpIsInf(res)), st)
            return res, None

        if tag == "fneg" and len(expr) >= 3:
            a, _ = self._eval_op(expr[2], st)
            return z3.fpNeg(a), None

        if tag in ("feq", "fne", "flt", "fle", "fgt", "fge") and len(expr) >= 4:
            a, _ = self._eval_op(expr[2], st)
            b, _ = self._eval_op(expr[3], st)
            if tag == "feq":
                return z3.fpEQ(a, b), None
            if tag == "fne":
                return z3.fpNEQ(a, b), None
            if tag == "flt":
                return z3.fpLT(a, b), None
            if tag == "fle":
                return z3.fpLEQ(a, b), None
            if tag == "fgt":
                return z3.fpGT(a, b), None
            return z3.fpGEQ(a, b), None

        # Conversions
        if tag == "iconv" and len(expr) >= 3:
            dst_ty = parse_type(expr[1], self.module.layout)
            a, _ = self._eval_op(expr[2], st)
            if isinstance(dst_ty, BoolType):
                if z3.is_bool(a):
                    return a, None
                return a != z3.BitVecVal(0, a.size()), None
            if isinstance(dst_ty, IntType):
                if z3.is_bool(a):
                    return z3.If(a, z3.BitVecVal(1, dst_ty.width), z3.BitVecVal(0, dst_ty.width)), None
                if isinstance(a, z3.BitVecRef):
                    if a.size() == dst_ty.width:
                        return a, None
                    if a.size() < dst_ty.width:
                        return (z3.SignExt(dst_ty.width - a.size(), a) if dst_ty.signed else z3.ZeroExt(dst_ty.width - a.size(), a)), None
                    return z3.Extract(dst_ty.width - 1, 0, a), None
            return a, None

        if tag in ("call", "icall"):
            return self._exec_call(expr, ty, st)

        return self._fresh("expr", ty), None

    def _exec_call(self, expr: list, ret_ty: Type, st: State) -> tuple[z3.ExprRef, PtrMeta | None]:
        # (call RET &"fn" ARG...)
        if len(expr) < 3 or not isinstance(expr[2], Sym) or expr[2].sigil != "&":
            return self._fresh("icall", ret_ty), None
        callee = expr[2].name
        arg_ops = expr[3:]
        arg_vals: list[tuple[z3.ExprRef, PtrMeta | None]] = [self._eval_op(a, st) for a in arg_ops]

        # Recursive self-call termination check
        if callee == self._cur_func.name and self._entry_decreases:
            callee_state = State(path_cond=list(st.path_cond))
            for idx, p in enumerate(self._cur_func.params):
                if idx < len(arg_vals):
                    callee_state.regs[p.reg] = (p.ty, arg_vals[idx][0])
            for dcl, entry_m in self._entry_decreases:
                call_m = self._eval_spec_int(dcl.expr, callee_state, self._cur_func)
                self._add_ob("termination (recursion lower bound)", f"measure `{dcl.source}` >= 0", call_m >= 0, st)
                self._add_ob("termination (recursion decreases)", f"measure `{dcl.source}` decreases on recursive call", call_m < entry_m, st)

        spec, std_entry = self._find_spec(callee)
        if std_entry is not None:
            self.used_stdlib.add(std_entry.name)

        res_val = self._fresh("call_res", ret_ty)
        res_meta: PtrMeta | None = None

        if spec is None:
            # External function without contract
            if callee not in self.module.functions:
                self.unverified_externs.add(demangle(callee))
            # Conservatively reset pointees of pointer arguments
            for av, am in arg_vals:
                if am is not None:
                    self._havoc_base(am.base_id, st)
            return res_val, None

        if callee not in self.module.functions and std_entry is None:
            self.trusted_externs.add(demangle(callee))

        # Check callee exceptions against caller noexcept
        if self._cur_noexcept:
            for cl in spec.of_kind("throws"):
                tcond = self._eval_spec_bool(cl.expr, st, self._cur_func, call_args=arg_vals, callee_spec=spec)
                self._add_ob(
                    "exception: escapes noexcept function",
                    f"`{spec.name}` throws when `{cl.source}`, which is not ruled out",
                    z3.Not(tcond),
                    st,
                )

        # Check requires
        for cl in spec.of_kind("requires"):
            rcond = self._eval_spec_bool(cl.expr, st, self._cur_func, call_args=arg_vals, callee_spec=spec)
            self._add_ob(
                "precondition of the callee",
                f"`{spec.name}` requires `{cl.source}` to hold before the call",
                rcond,
                st,
            )

        # Handle acquires / releases / owns / allocates / frees / derives / invalidates / sets / clears / returns / counts
        for cl in spec.of_kind("acquires"):
            lk_name = self._resolve_lock_name(cl.expr, arg_ops, arg_vals)
            if lk_name in st.locks:
                self._add_ob("double lock acquisition", f"lock `{lk_name}` is already held", z3.BoolVal(False), st)
            else:
                for prev in st.locks:
                    st.lock_order_edges.append((prev, lk_name))
                st.locks.append(lk_name)
                # Check if guard owns this lock (owns clause)
                for ocl in spec.of_kind("owns"):
                    if arg_vals and arg_vals[0][1] is not None:
                        st.owns[arg_vals[0][1].base_id] = ("lock", lk_name)

        if not spec.of_kind("acquires") and spec.of_kind("owns"):
            # e.g., unique_ptr owns arg1
            for ocl in spec.of_kind("owns"):
                target_id = self._resolve_arg_base(ocl.expr, arg_vals)
                if target_id and arg_vals and arg_vals[0][1] is not None:
                    st.owns[arg_vals[0][1].base_id] = ("heap", target_id)

        for cl in spec.of_kind("releases"):
            lk_name = self._resolve_release_name(cl.expr, arg_ops, arg_vals, st)
            if lk_name not in st.locks:
                self._add_ob("stray lock release", f"lock `{lk_name}` is not held when released", z3.BoolVal(False), st)
            else:
                st.locks.remove(lk_name)

        for cl in spec.of_kind("allocates"):
            self._fresh_counter += 1
            hid = f"heap:{self._fresh_counter}"
            label = std_entry.result_label if std_entry and std_entry.result_label else f"return value of {spec.name}()"
            st.resources[hid] = ResourceInfo(label=label, qualifier=cl.qualifier, alive=True, loc=st.loc)
            res_meta = PtrMeta(base_id=hid, offset=z3.BitVecVal(0, self.ptr_width), is_heap=True, nonnull=True)
            st.path_cond.append(res_val != z3.BitVecVal(0, self.ptr_width))

        for cl in spec.of_kind("frees"):
            target_id = self._resolve_free_target(cl.expr, arg_vals, st)
            if target_id is None or target_id not in st.resources:
                self._add_ob("double free or invalid free", f"releasing storage not currently held", z3.BoolVal(False), st)
            else:
                res = st.resources[target_id]
                if not res.alive:
                    self._add_ob("double free", f"storage `{res.label}` has already been freed", z3.BoolVal(False), st)
                elif cl.qualifier and res.qualifier and cl.qualifier != res.qualifier:
                    self._add_ob("mismatched deallocation", f"{res.qualifier} storage freed with {cl.qualifier}", z3.BoolVal(False), st)
                else:
                    res.alive = False

        for cl in spec.of_kind("sets"):
            if isinstance(cl.expr, spec_mod.Ref) and cl.expr.name == "engaged" and arg_vals and arg_vals[0][1]:
                st.engaged[arg_vals[0][1].base_id] = z3.BoolVal(True)
        for cl in spec.of_kind("clears"):
            if isinstance(cl.expr, spec_mod.Ref) and cl.expr.name == "engaged" and arg_vals and arg_vals[0][1]:
                st.engaged[arg_vals[0][1].base_id] = z3.BoolVal(False)
        for cl in spec.of_kind("returns"):
            if isinstance(cl.expr, spec_mod.Ref) and cl.expr.name == "engaged" and arg_vals and arg_vals[0][1]:
                eng = st.engaged.get(arg_vals[0][1].base_id)
                if eng is not None and z3.is_bool(res_val):
                    st.path_cond.append(res_val == eng)
        for cl in spec.of_kind("counts"):
            if isinstance(cl.expr, spec_mod.Ref) and cl.expr.name == "size" and arg_vals and arg_vals[0][1]:
                bid = arg_vals[0][1].base_id
                if bid not in st.sizes:
                    st.sizes[bid] = self._fresh_bv(f"size_{bid}", 64)
                sz = st.sizes[bid]
                if isinstance(res_val, z3.BitVecRef):
                    res_64 = z3.ZeroExt(64 - res_val.size(), res_val) if res_val.size() < 64 else res_val
                    st.path_cond.append(res_64 == sz)

        for cl in spec.of_kind("derives"):
            bid = self._resolve_arg_base(cl.expr, arg_vals, callee_spec=spec)
            if bid:
                gen = st.generations.get(bid, 0)
                if isinstance(ret_ty, PtrType):
                    st.path_cond.append(res_val != z3.BitVecVal(0, self.ptr_width))
                res_meta = PtrMeta(
                    base_id=f"derived:{bid}",
                    offset=z3.BitVecVal(0, self.ptr_width),
                    nonnull=True,
                    derived_from=(bid, gen),
                )

        if std_entry is not None and isinstance(ret_ty, PtrType) and res_meta is None:
            # C++ stdlib reference-returning methods (e.g. optional::operator*, optional::value)
            st.path_cond.append(res_val != z3.BitVecVal(0, self.ptr_width))
            res_meta = PtrMeta(base_id="stdlib:ref", offset=z3.BitVecVal(0, self.ptr_width), nonnull=True)

        for cl in spec.of_kind("invalidates"):
            bid = self._resolve_arg_base(cl.expr, arg_vals, callee_spec=spec)
            if bid:
                st.generations[bid] = st.generations.get(bid, 0) + 1

        # Apply modifies frame condition
        mod_clauses = spec.of_kind("modifies")
        if mod_clauses:
            for mcl in mod_clauses:
                self._apply_modifies(mcl.expr, arg_vals, st, callee_spec=spec)
        elif not spec.of_kind("acquires") and not spec.of_kind("releases") and not spec.of_kind("frees") and not spec.of_kind("allocates") and not spec.of_kind("returns") and not spec.of_kind("counts") and not spec.of_kind("sets") and not spec.of_kind("clears"):
            # No modifies clause: conservatively havoc pointer arguments
            for av, am in arg_vals:
                if am is not None:
                    self._havoc_base(am.base_id, st)

        # Assume ensures
        for cl in spec.of_kind("ensures"):
            econd = self._eval_spec_bool(cl.expr, st, self._cur_func, result_val=res_val, result_name=cl.result_name, call_args=arg_vals, callee_spec=spec)
            st.path_cond.append(econd)

        return res_val, res_meta

    def _havoc_base(self, base_id: str, st: State) -> None:
        if base_id.startswith("slot:"):
            sname = base_id.removeprefix("slot:")
            if sname in st.slots:
                ty = st.slots[sname][0]
                st.slots[sname] = (ty, self._fresh(f"mod_{sname}", ty))
        if base_id in st.mem_arrays:
            elem_w, _ = st.mem_arrays[base_id]
            self._fresh_counter += 1
            st.mem_arrays[base_id] = (elem_w, z3.Array(f"mod_arr_{self._fresh_counter}", z3.BitVecSort(self.ptr_width), z3.BitVecSort(elem_w)))
        if base_id in st.scalar_mem:
            st.scalar_mem[base_id] = self._fresh_bv("mod_mem", st.scalar_mem[base_id].size())

    def _apply_modifies(
        self,
        expr: spec_mod.Expr,
        arg_vals: list[tuple[z3.ExprRef, PtrMeta | None]],
        st: State,
        callee_spec: spec_mod.FunctionSpec | None = None,
    ) -> None:
        if isinstance(expr, spec_mod.Range):
            bid = self._resolve_arg_base(expr.base, arg_vals, callee_spec=callee_spec)
            if bid and bid in st.mem_arrays:
                elem_w, old_arr = st.mem_arrays[bid]
                lo = self._eval_spec_int(expr.low, st, self._cur_func, call_args=arg_vals, callee_spec=callee_spec)
                hi = self._eval_spec_int(expr.high, st, self._cur_func, call_args=arg_vals, callee_spec=callee_spec)
                lo_bv = z3.Extract(self.ptr_width - 1, 0, lo)
                hi_bv = z3.Extract(self.ptr_width - 1, 0, hi)
                self._fresh_counter += 1
                fresh_arr = z3.Array(f"mod_rng_{self._fresh_counter}", z3.BitVecSort(self.ptr_width), z3.BitVecSort(elem_w))
                idx = z3.BitVec("_idx", self.ptr_width)
                # Keep elements outside [lo, hi]
                new_arr = z3.Lambda([idx], z3.If(z3.And(lo_bv <= idx, idx <= hi_bv), z3.Select(fresh_arr, idx), z3.Select(old_arr, idx)))
                st.mem_arrays[bid] = (elem_w, new_arr)
            return
        bid = self._resolve_arg_base(expr, arg_vals, callee_spec=callee_spec)
        if bid:
            self._havoc_base(bid, st)

    def _resolve_arg_base(
        self,
        expr: spec_mod.Expr,
        arg_vals: list[tuple[z3.ExprRef, PtrMeta | None]],
        callee_spec: spec_mod.FunctionSpec | None = None,
    ) -> str | None:
        if isinstance(expr, spec_mod.Ref):
            name = expr.name
            if name == "this":
                return arg_vals[0][1].base_id if arg_vals and arg_vals[0][1] else None
            if name.startswith("arg") and name[3:].isdigit():
                idx = int(name[3:])
                return arg_vals[idx][1].base_id if idx < len(arg_vals) and arg_vals[idx][1] else None
            if callee_spec and name in callee_spec.param_names:
                idx = callee_spec.param_names.index(name)
                return arg_vals[idx][1].base_id if idx < len(arg_vals) and arg_vals[idx][1] else None
            if arg_vals and arg_vals[0][1]:
                return arg_vals[0][1].base_id
        return None

    def _resolve_lock_name(self, expr: spec_mod.Expr, arg_ops: list, arg_vals: list[tuple[z3.ExprRef, PtrMeta | None]]) -> str:
        if isinstance(expr, spec_mod.Ref):
            if expr.name == "this" and arg_vals and arg_vals[0][1]:
                return arg_vals[0][1].base_id.removeprefix("global:").removeprefix("slot:").removeprefix("param:")
            if expr.name.startswith("arg") and expr.name[3:].isdigit():
                idx = int(expr.name[3:])
                if idx < len(arg_vals) and arg_vals[idx][1]:
                    return arg_vals[idx][1].base_id.removeprefix("global:").removeprefix("slot:").removeprefix("param:")
            return expr.name
        return "lock"

    def _resolve_release_name(self, expr: spec_mod.Expr, arg_ops: list, arg_vals: list[tuple[z3.ExprRef, PtrMeta | None]], st: State) -> str:
        if isinstance(expr, spec_mod.Ref) and expr.name == "owned":
            if arg_vals and arg_vals[0][1] and arg_vals[0][1].base_id in st.owns:
                return st.owns[arg_vals[0][1].base_id][1]
        return self._resolve_lock_name(expr, arg_ops, arg_vals)

    def _resolve_free_target(self, expr: spec_mod.Expr, arg_vals: list[tuple[z3.ExprRef, PtrMeta | None]], st: State) -> str | None:
        if isinstance(expr, spec_mod.Ref) and expr.name == "owned":
            if arg_vals and arg_vals[0][1] and arg_vals[0][1].base_id in st.owns:
                return st.owns[arg_vals[0][1].base_id][1]
        return self._resolve_arg_base(expr, arg_vals)

    def _to_bool(self, val: z3.ExprRef) -> z3.BoolRef:
        if z3.is_bool(val):
            return val
        if isinstance(val, z3.BitVecRef):
            return val != z3.BitVecVal(0, val.size())
        return z3.BoolVal(True)

    # --- Spec Expression Evaluator ---

    def _eval_spec_bool(
        self,
        expr: spec_mod.Expr,
        st: State,
        func: Func,
        result_val: z3.ExprRef | None = None,
        result_name: str | None = None,
        call_args: list[tuple[z3.ExprRef, PtrMeta | None]] | None = None,
        env_bind: dict[str, z3.ExprRef] | None = None,
        callee_spec: spec_mod.FunctionSpec | None = None,
    ) -> z3.BoolRef:
        val = self._eval_spec(expr, st, func, result_val, result_name, call_args, env_bind, callee_spec)
        return self._to_bool(val)

    def _eval_spec_int(
        self,
        expr: spec_mod.Expr,
        st: State,
        func: Func,
        result_val: z3.ExprRef | None = None,
        result_name: str | None = None,
        call_args: list[tuple[z3.ExprRef, PtrMeta | None]] | None = None,
        env_bind: dict[str, z3.ExprRef] | None = None,
        callee_spec: spec_mod.FunctionSpec | None = None,
    ) -> z3.BitVecRef:
        val = self._eval_spec(expr, st, func, result_val, result_name, call_args, env_bind, callee_spec)
        if z3.is_bool(val):
            return z3.If(val, z3.BitVecVal(1, SPEC_BV_WIDTH), z3.BitVecVal(0, SPEC_BV_WIDTH))
        if isinstance(val, z3.BitVecRef):
            if val.size() < SPEC_BV_WIDTH:
                return z3.SignExt(SPEC_BV_WIDTH - val.size(), val)
            if val.size() > SPEC_BV_WIDTH:
                return z3.Extract(SPEC_BV_WIDTH - 1, 0, val)
            return val
        return z3.BitVecVal(0, SPEC_BV_WIDTH)

    def _to_spec_bv(self, val: z3.ExprRef) -> z3.BitVecRef:
        if z3.is_bool(val):
            return z3.If(val, z3.BitVecVal(1, SPEC_BV_WIDTH), z3.BitVecVal(0, SPEC_BV_WIDTH))
        if isinstance(val, z3.BitVecRef):
            if val.size() < SPEC_BV_WIDTH:
                return z3.SignExt(SPEC_BV_WIDTH - val.size(), val)
            return val
        return z3.BitVecVal(0, SPEC_BV_WIDTH)

    def _eval_spec(
        self,
        expr: spec_mod.Expr,
        st: State,
        func: Func,
        result_val: z3.ExprRef | None = None,
        result_name: str | None = None,
        call_args: list[tuple[z3.ExprRef, PtrMeta | None]] | None = None,
        env_bind: dict[str, z3.ExprRef] | None = None,
        callee_spec: spec_mod.FunctionSpec | None = None,
    ) -> z3.ExprRef:
        bind = env_bind or {}

        if isinstance(expr, spec_mod.Num):
            return z3.BitVecVal(expr.value, SPEC_BV_WIDTH)
        if isinstance(expr, spec_mod.Real):
            return z3.FPVal(expr.value, z3.Float64())
        if isinstance(expr, spec_mod.Ref):
            name = expr.name
            if name in bind:
                return bind[name]
            if name == "true":
                return z3.BoolVal(True)
            if name == "false":
                return z3.BoolVal(False)
            if name == "nullptr":
                return z3.BitVecVal(0, self.ptr_width)
            if name == "result" or (result_name and name == result_name):
                if result_val is not None:
                    return result_val
            if call_args is not None:
                if name == "this" and call_args:
                    return call_args[0][0]
                if name.startswith("arg") and name[3:].isdigit():
                    idx = int(name[3:])
                    if idx < len(call_args):
                        av = call_args[idx][0]
                        if isinstance(av, z3.BitVecRef) and av.size() == 64:
                            return z3.ZeroExt(SPEC_BV_WIDTH - 64, av)
                        return av
                if callee_spec and name in callee_spec.param_names:
                    idx = callee_spec.param_names.index(name)
                    if idx < len(call_args):
                        return call_args[idx][0]
            consts = self.env.constants()
            if name in consts:
                return z3.BitVecVal(consts[name], SPEC_BV_WIDTH)
            # Parameter or local slot
            for p in func.params:
                if p.name == name and p.reg in st.regs:
                    return st.regs[p.reg][1]
            if name in st.slots:
                return st.slots[name][1]
            if name in st.globals_val:
                return st.globals_val[name][1]
            return z3.BitVec(f"spec_{name}", SPEC_BV_WIDTH)

        if isinstance(expr, spec_mod.Unary):
            op = expr.op
            v = self._eval_spec(expr.operand, st, func, result_val, result_name, call_args, bind)
            if op == "-":
                if isinstance(v, z3.FPRef):
                    return z3.fpNeg(v)
                return -self._to_spec_bv(v)
            if op == "+":
                return v
            if op == "¬":
                return z3.Not(self._to_bool(v))
            if op == "*":
                if isinstance(expr.operand, spec_mod.Ref):
                    pname = expr.operand.name
                    if call_args is not None:
                        idx = 0
                        if pname.startswith("arg") and pname[3:].isdigit():
                            idx = int(pname[3:])
                        elif callee_spec and pname in callee_spec.param_names:
                            idx = callee_spec.param_names.index(pname)
                        elif self._cur_spec and pname in self._cur_spec.param_names:
                            idx = self._cur_spec.param_names.index(pname)
                        if idx < len(call_args) and call_args[idx][1]:
                            bid = call_args[idx][1].base_id
                            if bid.startswith("slot:"):
                                sname = bid.removeprefix("slot:")
                                if sname in st.slots:
                                    return st.slots[sname][1]
                            if bid not in st.scalar_mem:
                                st.scalar_mem[bid] = self._fresh_bv(f"deref_{bid}", 32)
                            return st.scalar_mem[bid]
                    for p in func.params:
                        if p.name == pname:
                            bid = f"param:{pname}"
                            if bid not in st.scalar_mem:
                                pt_ty = p.ty.pointee if isinstance(p.ty, PtrType) else IntType(True, 32)
                                st.scalar_mem[bid] = self._fresh(f"deref_{pname}", pt_ty)
                            return st.scalar_mem[bid]
                return z3.BitVec(f"deref_{self._fresh_counter}", SPEC_BV_WIDTH)

        if isinstance(expr, spec_mod.Binary):
            op = expr.op
            if op == "×":
                return z3.And(
                    self._eval_spec_bool(expr.lhs, st, func, result_val, result_name, call_args, bind, callee_spec),
                    self._eval_spec_bool(expr.rhs, st, func, result_val, result_name, call_args, bind, callee_spec),
                )
            if op == "∨":
                return z3.Or(
                    self._eval_spec_bool(expr.lhs, st, func, result_val, result_name, call_args, bind, callee_spec),
                    self._eval_spec_bool(expr.rhs, st, func, result_val, result_name, call_args, bind, callee_spec),
                )
            if op == "→":
                return z3.Implies(
                    self._eval_spec_bool(expr.lhs, st, func, result_val, result_name, call_args, bind, callee_spec),
                    self._eval_spec_bool(expr.rhs, st, func, result_val, result_name, call_args, bind, callee_spec),
                )
            lv = self._eval_spec(expr.lhs, st, func, result_val, result_name, call_args, bind, callee_spec)
            rv = self._eval_spec(expr.rhs, st, func, result_val, result_name, call_args, bind, callee_spec)
            if isinstance(lv, z3.FPRef) or isinstance(rv, z3.FPRef):
                lf = lv if isinstance(lv, z3.FPRef) else z3.FPVal(0.0, z3.Float64())
                rf = rv if isinstance(rv, z3.FPRef) else z3.FPVal(0.0, z3.Float64())
                if op == "≡":
                    return z3.fpEQ(lf, rf)
                if op == "≢":
                    return z3.fpNEQ(lf, rf)
                if op == "<":
                    return z3.fpLT(lf, rf)
                if op == "≤":
                    return z3.fpLEQ(lf, rf)
                if op == ">":
                    return z3.fpGT(lf, rf)
                if op == "≥":
                    return z3.fpGEQ(lf, rf)
            # Pointer comparison with nullptr
            if isinstance(lv, z3.BitVecRef) and isinstance(rv, z3.BitVecRef) and lv.size() == rv.size() and op in ("≡", "≢"):
                return (lv == rv) if op == "≡" else (lv != rv)
            lb = self._to_spec_bv(lv)
            rb = self._to_spec_bv(rv)
            if op == "≡":
                return lb == rb
            if op == "≢":
                return lb != rb
            if op == "<":
                return lb < rb
            if op == "≤":
                return lb <= rb
            if op == ">":
                return lb > rb
            if op == "≥":
                return lb >= rb
            if op == "+":
                return lb + rb
            if op == "-":
                return lb - rb
            if op == "*":
                return lb * rb
            if op == "/":
                return lb / rb
            if op == "%":
                return z3.SRem(lb, rb)
            if op == "<<":
                return lb << rb
            if op == ">>":
                return lb >> rb

        if isinstance(expr, spec_mod.Cond):
            c = self._eval_spec_bool(expr.cond, st, func, result_val, result_name, call_args, bind)
            t = self._eval_spec(expr.then, st, func, result_val, result_name, call_args, bind)
            e = self._eval_spec(expr.otherwise, st, func, result_val, result_name, call_args, bind)
            if z3.is_bool(t) and z3.is_bool(e):
                return z3.If(c, t, e)
            return z3.If(c, self._to_spec_bv(t), self._to_spec_bv(e))

        if isinstance(expr, spec_mod.Let):
            v = self._eval_spec(expr.value, st, func, result_val, result_name, call_args, bind)
            nb = dict(bind)
            nb[expr.name] = v
            return self._eval_spec(expr.body, st, func, result_val, result_name, call_args, nb)

        if isinstance(expr, spec_mod.Index):
            idx = self._eval_spec_int(expr.index, st, func, result_val, result_name, call_args, bind)
            idx_p = z3.Extract(self.ptr_width - 1, 0, idx)
            if isinstance(expr.base, spec_mod.Ref):
                bname = expr.base.name
                bid = f"slot:{bname}" if f"slot:{bname}" in st.mem_arrays else f"param:{bname}"
                if bid in st.mem_arrays:
                    return z3.Select(st.mem_arrays[bid][1], idx_p)
            return z3.BitVec(f"idx_{self._fresh_counter}", SPEC_BV_WIDTH)

        if isinstance(expr, spec_mod.Call):
            cname = expr.name
            args = [self._eval_spec(a, st, func, result_val, result_name, call_args, bind) for a in expr.args]
            if cname == "abs" and len(args) == 1:
                x = self._to_spec_bv(args[0])
                return z3.If(x < 0, -x, x)
            if cname == "min" and len(args) == 2:
                a, b = self._to_spec_bv(args[0]), self._to_spec_bv(args[1])
                return z3.If(a <= b, a, b)
            if cname == "max" and len(args) == 2:
                a, b = self._to_spec_bv(args[0]), self._to_spec_bv(args[1])
                return z3.If(a >= b, a, b)
            if cname == "cond" and len(args) == 3:
                c = self._to_bool(args[0])
                if z3.is_bool(args[1]) and z3.is_bool(args[2]):
                    return z3.If(c, args[1], args[2])
                return z3.If(c, self._to_spec_bv(args[1]), self._to_spec_bv(args[2]))
            if cname == "isnan" and len(args) == 1 and isinstance(args[0], z3.FPRef):
                return z3.fpIsNaN(args[0])
            if cname == "isinf" and len(args) == 1 and isinstance(args[0], z3.FPRef):
                return z3.fpIsInf(args[0])
            if cname == "isfinite" and len(args) == 1 and isinstance(args[0], z3.FPRef):
                return z3.And(z3.Not(z3.fpIsNaN(args[0])), z3.Not(z3.fpIsInf(args[0])))
            if cname == "engaged" and len(expr.args) == 1:
                bid = self._resolve_arg_base(expr.args[0], call_args or [])
                if bid and bid in st.engaged:
                    return st.engaged[bid]
                if isinstance(expr.args[0], spec_mod.Ref):
                    bid2 = f"param:{expr.args[0].name}"
                    if bid2 in st.engaged:
                        return st.engaged[bid2]
            if cname == "size" and len(expr.args) == 1:
                bid = self._resolve_arg_base(expr.args[0], call_args or [])
                if bid and bid in st.sizes:
                    sz = st.sizes[bid]
                    return z3.ZeroExt(SPEC_BV_WIDTH - sz.size(), sz)
                if isinstance(expr.args[0], spec_mod.Ref):
                    bid2 = f"param:{expr.args[0].name}"
                    if bid2 in st.sizes:
                        sz = st.sizes[bid2]
                        return z3.ZeroExt(SPEC_BV_WIDTH - sz.size(), sz)

        return z3.BoolVal(True)
