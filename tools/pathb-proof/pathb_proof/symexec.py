"""Symbolic execution and verification condition generator for Path B IR (solver-independent)."""

from __future__ import annotations

import copy
from dataclasses import dataclass, field
from typing import Any

from . import spec as spec_mod
from . import stdlib
from .ir_parse import Func, Module, demangle
from .sexp import Atom, Str, Sym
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
    s_and,
    s_implies,
    s_is_bool,
    s_is_fp,
    s_not,
    s_or,
    s_sext,
    s_trunc,
    s_width,
    s_zext,
)
from .target import Environment
from .types import (
    ArrayType,
    BoolType,
    FloatType,
    IntType,
    PtrType,
    StructType,
    Type,
    VoidType,
    parse_type,
    type_size,
)

SPEC_BV_WIDTH = 128
_EH_SLOTS_STRUCTS = {"__C8", "__C2", "__C7"}


class UnsupportedConstruct(Exception):
    pass


@dataclass
class Obligation:
    kind: str
    message: str
    condition: SVal
    path_cond: list[SVal]
    loc: tuple[str, int] | None = None
    stmt_text: str = ""
    watched: dict[str, SVal] = field(default_factory=dict)
    detail: str = ""
    prefer_int: bool = False


@dataclass
class PtrMeta:
    base_id: str
    offset: SVal | None = None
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
    path_cond: list[SVal] = field(default_factory=list)
    regs: dict[str, tuple[Type, SVal]] = field(default_factory=dict)
    slots: dict[str, tuple[Type, SVal]] = field(default_factory=dict)
    slot_init: set[str] = field(default_factory=set)
    slot_alive: set[str] = field(default_factory=set)
    globals_val: dict[str, tuple[Type, SVal]] = field(default_factory=dict)
    addr_meta: dict[str, PtrMeta] = field(default_factory=dict)
    mem_arrays: dict[str, tuple[int, SVal]] = field(default_factory=dict)
    scalar_mem: dict[str, SVal] = field(default_factory=dict)
    locks: list[str] = field(default_factory=list)
    lock_order_edges: list[tuple[str, str]] = field(default_factory=list)
    resources: dict[str, ResourceInfo] = field(default_factory=dict)
    owns: dict[str, tuple[str, str]] = field(default_factory=dict)
    engaged: dict[str, SVal] = field(default_factory=dict)
    sizes: dict[str, SVal] = field(default_factory=dict)
    generations: dict[str, int] = field(default_factory=dict)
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

    def _fresh(self, prefix: str, ty: Type) -> SVal:
        self._fresh_counter += 1
        name = f"{prefix}_{self._fresh_counter}"
        if isinstance(ty, BoolType):
            return SVar(name, "bool", 1, False)
        if isinstance(ty, IntType):
            return SVar(name, "int", ty.width, ty.signed)
        if isinstance(ty, FloatType):
            return SVar(name, "fp", ty.width, True)
        return SVar(name, "ptr", self.ptr_width, False)

    def _fresh_bv(self, prefix: str, width: int, signed: bool = True) -> SVar:
        self._fresh_counter += 1
        return SVar(f"{prefix}_{self._fresh_counter}", "int", width, signed)

    def _base_addr_bv(self, base_id: str) -> SVar:
        return SVar(f"addr_{base_id}", "ptr", self.ptr_width, False)

    def _is_eh_slot(self, name: str, slot_ty: Type | None) -> bool:
        return isinstance(slot_ty, StructType) and slot_ty.name in _EH_SLOTS_STRUCTS

    def _is_eh_stmt(self, stmt: list) -> bool:
        txt = repr(stmt)
        return "__curr_eh_stack_entry" in txt or "__eh_curr_region" in txt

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
        watched: dict[str, SVal] = {}

        for p in func.params:
            if isinstance(p.ty, IntType):
                val: SVal = SVar(p.name, "int", p.ty.width, p.ty.signed)
            elif isinstance(p.ty, BoolType):
                val = SVar(p.name, "bool", 1, False)
            elif isinstance(p.ty, FloatType):
                val = SVar(p.name, "fp", p.ty.width, True)
            else:
                val = SVar(p.name, "ptr", self.ptr_width, False)
            state.regs[p.reg] = (p.ty, val)
            watched[p.name] = val
            if isinstance(p.ty, PtrType):
                meta = PtrMeta(base_id=f"param:{p.name}", offset=SBVVal(0, self.ptr_width), nonnull=p.is_nonnull)
                state.addr_meta[f"reg:{p.reg}"] = meta
                if p.is_nonnull:
                    state.path_cond.append(SBinOp("ne", val, SBVVal(0, self.ptr_width), width=1))
                eng = SVar(f"{p.name}.engaged", "bool", 1, False)
                state.engaged[meta.base_id] = eng
                watched[f"{p.name}.engaged"] = eng
                sz = SVar(f"{p.name}.size", "int", 64, False)
                state.sizes[meta.base_id] = sz
                watched[f"{p.name}.size"] = sz

        for sname, slot in func.slots.items():
            if self._is_eh_slot(sname, slot.ty):
                continue
            state.slot_alive.add(sname)
            if isinstance(slot.ty, StructType):
                bid = f"slot:{sname}"
                if bid not in state.engaged:
                    state.engaged[bid] = SVar(f"{sname}.engaged", "bool", 1, False)
                if bid not in state.sizes:
                    state.sizes[bid] = SVar(f"{sname}.size", "int", 64, False)
            if isinstance(slot.ty, ArrayType) and slot.ty.count is not None:
                elem_w = 64
                if isinstance(slot.ty.element, IntType):
                    elem_w = slot.ty.element.width
                elif isinstance(slot.ty.element, FloatType):
                    elem_w = slot.ty.element.width
                state.mem_arrays[f"slot:{sname}"] = (elem_w, SArrayVar(f"arr_{sname}", elem_w))

        self._watched = watched

        if spec is not None:
            for cl in spec.of_kind("assume") + spec.of_kind("requires"):
                state.path_cond.append(self._eval_spec_bool(cl.expr, state, func))

        self._entry_decreases: list[tuple[spec_mod.Clause, SVal]] = []
        if spec is not None:
            for cl in spec.of_kind("decreases"):
                if cl.label is None:
                    self._entry_decreases.append((cl, self._eval_spec_int(cl.expr, state, func)))

        self._loop_counter = 0
        out_states = self._exec_stmts(func.body, state)

        for st in out_states:
            self._check_exit_state(st)
            self.lock_edges.extend(st.lock_order_edges)

        has_decreases = spec is not None and len(spec.of_kind("decreases")) > 0
        self.total_correctness = has_decreases and self.bounded_loops == 0

    def _check_exit_state(self, st: State) -> None:
        for lk in st.locks:
            self.obligations.append(
                Obligation(
                    kind="lock leak",
                    message=f"forgotten lock release: `{lk}` is still held on leaving the function",
                    condition=SBoolVal(False),
                    path_cond=list(st.path_cond),
                    loc=st.loc,
                    watched=dict(self._watched),
                )
            )
        for res in st.resources.values():
            if res.alive:
                self.obligations.append(
                    Obligation(
                        kind="resource leak",
                        message=f"forgotten release of storage: {res.label}",
                        condition=SBoolVal(False),
                        path_cond=list(st.path_cond),
                        loc=st.loc,
                        watched=dict(self._watched),
                    )
                )

    def _add_ob(self, kind: str, msg: str, cond: SVal, st: State, detail: str = "", prefer_int: bool = False) -> None:
        self.obligations.append(
            Obligation(
                kind=kind,
                message=msg,
                condition=cond,
                path_cond=list(st.path_cond),
                loc=st.loc,
                detail=detail,
                watched=dict(self._watched),
                prefer_int=prefer_int,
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
            st.loc = (fname, int(str(stmt[2])))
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
            val, val_meta = self._eval_op(stmt[3], st)
            self._do_store(ty, stmt[2], val, val_meta, st)
            return [st]

        if tag == "copy" and len(stmt) >= 4:
            dst = stmt[2]
            if isinstance(dst, Sym) and dst.sigil == "$":
                st.slot_init.add(dst.name)
            return [st]

        if tag == "eval" and len(stmt) >= 2:
            self._eval_rval(stmt[1], VoidType(), st)
            return [st]

        if tag == "bounds" and len(stmt) >= 3:
            idx_val, _ = self._eval_op(stmt[1], st)
            cnt_val, _ = self._eval_op(stmt[2], st)
            w = max(s_width(idx_val), s_width(cnt_val), 64)
            idx_w = s_sext(idx_val, w)
            cnt_w = s_zext(cnt_val, w)
            cond = s_and(
                SBinOp("sge", idx_w, SBVVal(0, w), width=1),
                SBinOp("slt", idx_w, cnt_w, width=1),
            )
            self._add_ob("undefined behaviour: out-of-bounds access", "array index out of bounds", cond, st)
            return [st]

        if tag == "nonnull" and len(stmt) >= 2:
            ptr_val, meta = self._eval_op(stmt[1], st)
            pw = s_width(ptr_val)
            self._add_ob(
                "undefined behaviour: dereference of a null pointer",
                "pointer may be null",
                SBinOp("ne", ptr_val, SBVVal(0, pw), width=1),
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
                            SBoolVal(False),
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
            st_else.path_cond.append(s_not(cond_bool))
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
            if len(stmt) >= 2:
                ret_val, ret_meta = self._eval_op(stmt[1], st)
                if ret_meta is not None and ret_meta.is_local:
                    self._add_ob(
                        "undefined behaviour: returning a pointer to an object whose lifetime ends",
                        f"returning pointer to local `{ret_meta.base_id.removeprefix('slot:')}`",
                        SBoolVal(False),
                        st,
                    )
                if ret_meta is not None and ret_meta.is_heap and ret_meta.base_id in st.resources:
                    st.resources[ret_meta.base_id].alive = False
            if self._cur_spec is not None:
                for cl in self._cur_spec.of_kind("ensures"):
                    cond = self._eval_spec_bool(cl.expr, st, self._cur_func, result_val=ret_val, result_name=cl.result_name)
                    self._add_ob("postcondition", f"postcondition `{cl.source}`", cond, st, prefer_int=True)
            st.returned = True
            return [st]

        if tag == "unreachable":
            msg = "control reaches end of non-void function" if len(stmt) >= 2 and str(stmt[1]) == "missing-return" else "reaching unreachable code"
            self._add_ob("undefined behaviour: unreachable", msg, SBoolVal(False), st)
            st.returned = True
            return [st]

        if tag == "switch" and len(stmt) >= 3:
            return self._exec_switch(stmt, st)

        return [st]

    def _exec_switch(self, stmt: list, st: State) -> list[State]:
        sel_val, _ = self._eval_op(stmt[1], st)
        body_form = stmt[2]
        body_stmts = body_form[1:] if isinstance(body_form, list) and body_form and str(body_form[0]) == "body" else []
        arms: list[tuple[list[SVal], list]] = []
        cur_conds: list[SVal] = []
        cur_stmts: list = []
        is_default = False
        for s in body_stmts:
            if isinstance(s, list) and s and str(s[0]) == "case":
                if cur_stmts:
                    arms.append((cur_conds, cur_stmts))
                    cur_conds = []
                    cur_stmts = []
                cval, _ = self._eval_op(s[1], st)
                cur_conds.append(SBinOp("eq", sel_val, s_sext(cval, s_width(sel_val)), width=1))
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
        all_case_conds: list[SVal] = []
        for conds, arm_stmts in arms:
            all_case_conds.extend(conds)
            arm_st = st.clone()
            if conds:
                arm_st.path_cond.append(s_or(*conds))
            elif is_default and all_case_conds:
                arm_st.path_cond.append(s_not(s_or(*all_case_conds)))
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
            for inv in invs:
                cond = self._eval_spec_bool(inv.expr, st, self._cur_func)
                self._add_ob("loop invariant (base)", f"loop invariant `{inv.source}` on entry", cond, st, prefer_int=True)

            prefix_stmts, cond_expr, rest_body = self._split_loop_cond(body_stmts)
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
                self._add_ob("termination (lower bound)", f"measure `{d.source}` >= 0", SBinOp("sge", mb, SBVVal(0, SPEC_BV_WIDTH), width=1), step_st, prefer_int=True)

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
                        self._add_ob("loop invariant (preservation)", f"loop invariant `{inv.source}` preserved", icond, ast_st, prefer_int=True)
                    for d, mb in dec_before:
                        ma = self._eval_spec_int(d.expr, ast_st, self._cur_func)
                        self._add_ob("termination (decreases)", f"measure `{d.source}` decreases", SBinOp("slt", ma, mb, width=1), ast_st, prefer_int=True)

            exit_st = st.clone()
            self._havoc_modified(exit_st, mod_slots, mod_globals)
            for inv in invs:
                exit_st.path_cond.append(self._eval_spec_bool(inv.expr, exit_st, self._cur_func))
            if cond_expr is not None:
                for ps in self._exec_stmts(prefix_stmts, exit_st):
                    cval, _ = self._eval_op(cond_expr, ps)
                    ps.path_cond.append(s_not(self._to_bool(cval)))
                    exit_st = ps
            return [exit_st]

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
        exited.extend(active)
        return exited

    def _split_loop_cond(self, body_stmts: list) -> tuple[list, Any | None, list]:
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
            if str(node[0]) == "store" and len(node) >= 3 and isinstance(node[2], Sym):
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
                    SBoolVal(False),
                    st,
                )
        elif meta.base_id.startswith("heap:"):
            res = st.resources.get(meta.base_id)
            if res is not None and not res.alive:
                self._add_ob(
                    "undefined behaviour: access to freed storage",
                    f"{op_name} of `{res.label}`, already freed",
                    SBoolVal(False),
                    st,
                )

    def _do_store(self, ty: Type, addr_op: Any, val: SVal, val_meta: PtrMeta | None, st: State) -> None:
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
                            SBoolVal(False),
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
                v_adj = s_trunc(val, elem_w) if s_width(val) > elem_w else s_sext(val, elem_w)
                st.mem_arrays[meta.base_id] = (elem_w, SArrayStore(arr, idx, v_adj))
                return
            st.scalar_mem[meta.base_id] = val

    def _offset_to_index(self, off: SVal, elem_size: int) -> SVal:
        if elem_size <= 1:
            return off
        if isinstance(off, SBVVal):
            return SBVVal(off.value // elem_size, off.width)
        return SBinOp("sdiv", off, SBVVal(elem_size, s_width(off)), width=s_width(off))

    def _resolve_addr_meta(self, op: Any, st: State) -> PtrMeta | None:
        if isinstance(op, Sym):
            if op.sigil == "$":
                return PtrMeta(base_id=f"slot:{op.name}", offset=SBVVal(0, self.ptr_width), is_local=True)
            if op.sigil == "@":
                return PtrMeta(base_id=f"global:{op.name}", offset=SBVVal(0, self.ptr_width))
        key = f"reg:{op}" if isinstance(op, Atom) else None
        if key and key in st.addr_meta:
            return st.addr_meta[key]
        return None

    def _eval_op(self, op: Any, st: State) -> tuple[SVal, PtrMeta | None]:
        if isinstance(op, Atom):
            name = str(op)
            if name in st.regs:
                _, val = st.regs[name]
                return val, st.addr_meta.get(f"reg:{name}")
            if name.lstrip("-").isdigit():
                return SBVVal(int(name, 0), 64), None
            return SBVVal(0, 32), None
        if isinstance(op, Sym):
            if op.sigil == "$":
                sname = op.name
                slot = self._cur_func.slots.get(sname)
                cnt = slot.ty.count if (slot and isinstance(slot.ty, ArrayType)) else None
                esz = type_size(slot.ty.element, self.module.layout) if (slot and isinstance(slot.ty, ArrayType)) else 1
                bv = self._base_addr_bv(f"slot:{sname}")
                st.path_cond.append(SBinOp("ne", bv, SBVVal(0, self.ptr_width), width=1))
                return bv, PtrMeta(
                    base_id=f"slot:{sname}",
                    offset=SBVVal(0, self.ptr_width),
                    elem_size=esz,
                    array_count=cnt,
                    is_local=True,
                    nonnull=True,
                )
            if op.sigil == "@":
                gname = op.name
                bv = self._base_addr_bv(f"global:{gname}")
                st.path_cond.append(SBinOp("ne", bv, SBVVal(0, self.ptr_width), width=1))
                return bv, PtrMeta(base_id=f"global:{gname}", offset=SBVVal(0, self.ptr_width), nonnull=True)
            if op.sigil == "&":
                bv = self._base_addr_bv(f"fn:{op.name}")
                st.path_cond.append(SBinOp("ne", bv, SBVVal(0, self.ptr_width), width=1))
                return bv, None
        if isinstance(op, list) and op:
            tag = str(op[0])
            if tag == "const" and len(op) >= 3:
                ty = parse_type(op[1], self.module.layout)
                val_tok = str(op[2])
                if isinstance(ty, BoolType):
                    return SBoolVal(val_tok in ("true", "1")), None
                if isinstance(ty, IntType):
                    return SBVVal(int(val_tok, 0), ty.width), None
                if isinstance(ty, FloatType):
                    return SFPVal(float(val_tok), ty.width), None
                return SBVVal(int(val_tok, 0), self.ptr_width), None
            if tag == "null":
                return SBVVal(0, self.ptr_width), None
        return SBVVal(0, 32), None

    def _eval_rval(self, expr: Any, ty: Type, st: State) -> tuple[SVal, PtrMeta | None]:
        if not isinstance(expr, list) or not expr:
            return self._eval_op(expr, st)
        tag = str(expr[0])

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
                            SBoolVal(False),
                            st,
                        )
                    elif sname not in st.slot_init and self.env.language.uninitialized_read_is_ub:
                        if not sname.startswith("tmp"):
                            self._add_ob(
                                "undefined behaviour: reading an indeterminate value",
                                f"read of uninitialized variable `{sname}`",
                                SBoolVal(False),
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
                                SBoolVal(False),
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
                    return SArraySelect(arr, idx), None
                if meta.base_id in st.scalar_mem:
                    return st.scalar_mem[meta.base_id], None
            return self._fresh("mem", lty), None

        if tag == "bitcast" and len(expr) >= 3:
            return self._eval_op(expr[2], st)

        if tag == "offset" and len(expr) >= 3:
            base_v, base_m = self._eval_op(expr[1], st)
            off_n = int(str(expr[2]))
            res_v = SBinOp("add", base_v, SBVVal(off_n, self.ptr_width), width=self.ptr_width)
            if base_m is not None:
                if base_m.offset is None:
                    new_off: SVal = SBVVal(off_n, self.ptr_width)
                elif isinstance(base_m.offset, SBVVal):
                    new_off = SBVVal(base_m.offset.value + off_n, self.ptr_width)
                else:
                    new_off = SBinOp("add", base_m.offset, SBVVal(off_n, self.ptr_width), width=self.ptr_width)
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
            idx_p = s_sext(idx_v, self.ptr_width)
            if isinstance(idx_p, SBVVal):
                byte_off: SVal = SBVVal(idx_p.value * esz, self.ptr_width)
            else:
                byte_off = SBinOp("mul", idx_p, SBVVal(esz, self.ptr_width), width=self.ptr_width)
            res_v = SBinOp("add", base_v, byte_off, width=self.ptr_width)
            if base_m is not None:
                if base_m.offset is None:
                    new_off = byte_off
                elif isinstance(base_m.offset, SBVVal) and isinstance(byte_off, SBVVal):
                    new_off = SBVVal(base_m.offset.value + byte_off.value, self.ptr_width)
                else:
                    new_off = SBinOp("add", base_m.offset, byte_off, width=self.ptr_width)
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

        if tag in ("wadd", "nadd", "cadd", "wsub", "nsub", "csub", "wmul", "nmul", "cmul") and len(expr) >= 4:
            aty = parse_type(expr[1], self.module.layout)
            a, _ = self._eval_op(expr[2], st)
            b, _ = self._eval_op(expr[3], st)
            w = aty.width if isinstance(aty, IntType) else s_width(a)
            if tag in ("nadd", "cadd", "nsub", "csub", "nmul", "cmul") and isinstance(aty, IntType) and aty.signed:
                w2 = w * 2
                a_ext = s_sext(a, w2)
                b_ext = s_sext(b, w2)
                if tag.endswith("add"):
                    exact = SBinOp("add", a_ext, b_ext, width=w2)
                    op_name = "addition"
                elif tag.endswith("sub"):
                    exact = SBinOp("sub", a_ext, b_ext, width=w2)
                    op_name = "subtraction"
                else:
                    exact = SBinOp("mul", a_ext, b_ext, width=w2)
                    op_name = "multiplication"
                cond = s_and(
                    SBinOp("sge", exact, SBVVal(aty.min_value, w2), width=1),
                    SBinOp("sle", exact, SBVVal(aty.max_value, w2), width=1),
                )
                self._add_ob("undefined behaviour: signed integer overflow", f"overflow in signed integer {op_name} ({aty})", cond, st)
            bop = "add" if tag.endswith("add") else ("sub" if tag.endswith("sub") else "mul")
            return SBinOp(bop, a, b, width=w, signed=(isinstance(aty, IntType) and aty.signed)), None

        if tag in ("wneg", "cneg") and len(expr) >= 3:
            aty = parse_type(expr[1], self.module.layout)
            a, _ = self._eval_op(expr[2], st)
            if isinstance(aty, IntType) and aty.signed and aty.width >= self.env.target.int_width:
                self._add_ob(
                    "undefined behaviour: signed integer overflow",
                    f"overflow in signed integer negation ({aty})",
                    SBinOp("ne", a, SBVVal(aty.min_value, aty.width), width=1),
                    st,
                )
            return SUnOp("neg", a, width=s_width(a)), None

        if tag in ("cdiv", "crem", "udiv", "urem") and len(expr) >= 4:
            aty = parse_type(expr[1], self.module.layout)
            a, _ = self._eval_op(expr[2], st)
            b, _ = self._eval_op(expr[3], st)
            w = s_width(a)
            self._add_ob("undefined behaviour: division by zero", "divisor may be zero", SBinOp("ne", b, SBVVal(0, s_width(b)), width=1), st)
            if isinstance(aty, IntType) and aty.signed and tag in ("cdiv", "crem"):
                not_min_neg1 = s_not(s_and(SBinOp("eq", a, SBVVal(aty.min_value, w), width=1), SBinOp("eq", b, SBVVal(-1, s_width(b)), width=1)))
                self._add_ob("undefined behaviour: signed division overflow", "INT_MIN / -1 overflow", not_min_neg1, st)
                return SBinOp("sdiv" if tag == "cdiv" else "srem", a, b, width=w), None
            return SBinOp("udiv" if tag in ("udiv", "cdiv") else "urem", a, b, width=w, signed=False), None

        if tag in ("cshl", "cshr", "shl", "shr") and len(expr) >= 4:
            aty = parse_type(expr[1], self.module.layout)
            a, _ = self._eval_op(expr[2], st)
            b, _ = self._eval_op(expr[3], st)
            w = s_width(a)
            b_fit = s_sext(b, w) if s_width(b) < w else s_trunc(b, w)
            if tag in ("cshl", "cshr"):
                self._add_ob(
                    "undefined behaviour: invalid shift amount",
                    f"shift count out of range [0, {w - 1}]",
                    s_and(SBinOp("sge", b_fit, SBVVal(0, w), width=1), SBinOp("ult", b_fit, SBVVal(w, w), width=1)),
                    st,
                )
            if tag == "cshl" and isinstance(aty, IntType) and aty.signed:
                if self.env.language.left_shift_of_negative_is_ub:
                    self._add_ob("undefined behaviour: left shift of negative value", "left operand of << is negative", SBinOp("sge", a, SBVVal(0, w), width=1), st)
                if self.env.language.left_shift_overflow_is_ub:
                    w2 = w * 2
                    a2 = s_sext(a, w2)
                    b2 = s_zext(b_fit, w2)
                    shifted = SBinOp("shl", a2, b2, width=w2)
                    self._add_ob(
                        "undefined behaviour: left shift overflow",
                        "signed left shift overflows target type",
                        s_and(SBinOp("sge", shifted, SBVVal(aty.min_value, w2), width=1), SBinOp("sle", shifted, SBVVal(aty.max_value, w2), width=1)),
                        st,
                    )
            if tag in ("cshl", "shl"):
                return SBinOp("shl", a, b_fit, width=w), None
            if isinstance(aty, IntType) and aty.signed:
                return SBinOp("ashr", a, b_fit, width=w), None
            return SBinOp("lshr", a, b_fit, width=w, signed=False), None

        if tag in ("and", "or", "xor") and len(expr) >= 4:
            a, _ = self._eval_op(expr[2], st)
            b, _ = self._eval_op(expr[3], st)
            if s_is_bool(a):
                if tag == "and":
                    return s_and(a, b), None
                if tag == "or":
                    return s_or(a, b), None
                return SBinOp("ne", a, b, width=1), None
            return SBinOp({"and": "band", "or": "bor", "xor": "bxor"}[tag], a, b, width=s_width(a)), None

        if tag == "not" and len(expr) >= 3:
            a, _ = self._eval_op(expr[2], st)
            return (s_not(a) if s_is_bool(a) else SUnOp("bnot", a, width=s_width(a))), None

        if tag in ("eq", "eq.s", "eq.u", "ne", "ne.s", "ne.u", "lt.s", "lt.u", "le.s", "le.u", "gt.s", "gt.u", "ge.s", "ge.u") and len(expr) >= 4:
            a, _ = self._eval_op(expr[2], st)
            b, _ = self._eval_op(expr[3], st)
            op_map = {
                "eq": "eq", "eq.s": "eq", "eq.u": "eq",
                "ne": "ne", "ne.s": "ne", "ne.u": "ne",
                "lt.s": "slt", "lt.u": "ult",
                "le.s": "sle", "le.u": "ule",
                "gt.s": "sgt", "gt.u": "ugt",
                "ge.s": "sge", "ge.u": "uge",
            }
            return SBinOp(op_map[tag], a, b, width=1), None

        if tag in ("fadd", "fsub", "fmul", "fdiv") and len(expr) >= 4:
            a, _ = self._eval_op(expr[2], st)
            b, _ = self._eval_op(expr[3], st)
            res = SBinOp(tag, a, b, width=s_width(a))
            if self.check_nan:
                self._add_ob("floating point: NaN", "floating point operation may produce NaN", s_not(SUnOp("fp_isnan", res, width=1)), st)
                self._add_ob("floating point: infinity", "floating point operation may produce infinity", s_not(SUnOp("fp_isinf", res, width=1)), st)
            return res, None

        if tag == "fneg" and len(expr) >= 3:
            a, _ = self._eval_op(expr[2], st)
            return SUnOp("fp_neg", a, width=s_width(a)), None

        if tag in ("feq", "fne", "flt", "fle", "fgt", "fge") and len(expr) >= 4:
            a, _ = self._eval_op(expr[2], st)
            b, _ = self._eval_op(expr[3], st)
            return SBinOp(tag, a, b, width=1), None

        if tag == "iconv" and len(expr) >= 3:
            dst_ty = parse_type(expr[1], self.module.layout)
            a, _ = self._eval_op(expr[2], st)
            if isinstance(dst_ty, BoolType):
                return self._to_bool(a), None
            if isinstance(dst_ty, IntType):
                if s_is_bool(a):
                    return SIte(a, SBVVal(1, dst_ty.width), SBVVal(0, dst_ty.width)), None
                cur_w = s_width(a)
                if cur_w == dst_ty.width:
                    return a, None
                if cur_w < dst_ty.width:
                    return (s_sext(a, dst_ty.width) if dst_ty.signed else s_zext(a, dst_ty.width)), None
                return s_trunc(a, dst_ty.width), None
            return a, None

        if tag in ("call", "icall"):
            return self._exec_call(expr, ty, st)

        return self._fresh("expr", ty), None

    def _exec_call(self, expr: list, ret_ty: Type, st: State) -> tuple[SVal, PtrMeta | None]:
        if len(expr) < 3 or not isinstance(expr[2], Sym) or expr[2].sigil != "&":
            return self._fresh("icall", ret_ty), None
        callee = expr[2].name
        arg_ops = expr[3:]
        arg_vals: list[tuple[SVal, PtrMeta | None]] = [self._eval_op(a, st) for a in arg_ops]

        if callee == self._cur_func.name and self._entry_decreases:
            callee_state = State(path_cond=list(st.path_cond))
            for idx, p in enumerate(self._cur_func.params):
                if idx < len(arg_vals):
                    callee_state.regs[p.reg] = (p.ty, arg_vals[idx][0])
            for dcl, entry_m in self._entry_decreases:
                call_m = self._eval_spec_int(dcl.expr, callee_state, self._cur_func)
                self._add_ob("termination (recursion lower bound)", f"measure `{dcl.source}` >= 0", SBinOp("sge", call_m, SBVVal(0, SPEC_BV_WIDTH), width=1), st, prefer_int=True)
                self._add_ob("termination (recursion decreases)", f"measure `{dcl.source}` decreases on recursive call", SBinOp("slt", call_m, entry_m, width=1), st, prefer_int=True)

        spec, std_entry = self._find_spec(callee)
        if std_entry is not None:
            self.used_stdlib.add(std_entry.name)

        res_val = self._fresh("call_res", ret_ty)
        res_meta: PtrMeta | None = None

        if spec is None:
            if callee not in self.module.functions:
                self.unverified_externs.add(demangle(callee))
            for _, am in arg_vals:
                if am is not None:
                    self._havoc_base(am.base_id, st)
            return res_val, None

        if callee not in self.module.functions and std_entry is None:
            self.trusted_externs.add(demangle(callee))

        if self._cur_noexcept:
            for cl in spec.of_kind("throws"):
                tcond = self._eval_spec_bool(cl.expr, st, self._cur_func, call_args=arg_vals, callee_spec=spec)
                self._add_ob("exception: escapes noexcept function", f"`{spec.name}` throws when `{cl.source}`, which is not ruled out", s_not(tcond), st)

        for cl in spec.of_kind("requires"):
            rcond = self._eval_spec_bool(cl.expr, st, self._cur_func, call_args=arg_vals, callee_spec=spec)
            self._add_ob("precondition of the callee", f"`{spec.name}` requires `{cl.source}` to hold before the call", rcond, st)

        for cl in spec.of_kind("acquires"):
            lk_name = self._resolve_lock_name(cl.expr, arg_vals)
            if lk_name in st.locks:
                self._add_ob("double lock acquisition", f"lock `{lk_name}` is already held", SBoolVal(False), st)
            else:
                for prev in st.locks:
                    st.lock_order_edges.append((prev, lk_name))
                st.locks.append(lk_name)
                for _ in spec.of_kind("owns"):
                    if arg_vals and arg_vals[0][1] is not None:
                        st.owns[arg_vals[0][1].base_id] = ("lock", lk_name)

        if not spec.of_kind("acquires") and spec.of_kind("owns"):
            for ocl in spec.of_kind("owns"):
                target_id = self._resolve_arg_base(ocl.expr, arg_vals, callee_spec=spec)
                if target_id and arg_vals and arg_vals[0][1] is not None:
                    st.owns[arg_vals[0][1].base_id] = ("heap", target_id)

        for cl in spec.of_kind("releases"):
            lk_name = self._resolve_release_name(cl.expr, arg_vals, st)
            if lk_name not in st.locks:
                self._add_ob("stray lock release", f"lock `{lk_name}` is not held when released", SBoolVal(False), st)
            else:
                st.locks.remove(lk_name)

        for cl in spec.of_kind("allocates"):
            self._fresh_counter += 1
            hid = f"heap:{self._fresh_counter}"
            label = std_entry.result_label if std_entry and std_entry.result_label else f"return value of {spec.name}()"
            st.resources[hid] = ResourceInfo(label=label, qualifier=cl.qualifier, alive=True, loc=st.loc)
            res_meta = PtrMeta(base_id=hid, offset=SBVVal(0, self.ptr_width), is_heap=True, nonnull=True)
            st.path_cond.append(SBinOp("ne", res_val, SBVVal(0, self.ptr_width), width=1))

        for cl in spec.of_kind("frees"):
            target_id = self._resolve_free_target(cl.expr, arg_vals, st)
            if target_id is None or target_id not in st.resources:
                self._add_ob("double free or invalid free", "releasing storage not currently held", SBoolVal(False), st)
            else:
                res = st.resources[target_id]
                if not res.alive:
                    self._add_ob("double free", f"storage `{res.label}` has already been freed", SBoolVal(False), st)
                elif cl.qualifier and res.qualifier and cl.qualifier != res.qualifier:
                    self._add_ob("mismatched deallocation", f"{res.qualifier} storage freed with {cl.qualifier}", SBoolVal(False), st)
                else:
                    res.alive = False

        for cl in spec.of_kind("sets"):
            if isinstance(cl.expr, spec_mod.Ref) and cl.expr.name == "engaged" and arg_vals and arg_vals[0][1]:
                st.engaged[arg_vals[0][1].base_id] = SBoolVal(True)
        for cl in spec.of_kind("clears"):
            if isinstance(cl.expr, spec_mod.Ref) and cl.expr.name == "engaged" and arg_vals and arg_vals[0][1]:
                st.engaged[arg_vals[0][1].base_id] = SBoolVal(False)
        for cl in spec.of_kind("returns"):
            if isinstance(cl.expr, spec_mod.Ref) and cl.expr.name == "engaged" and arg_vals and arg_vals[0][1]:
                eng = st.engaged.get(arg_vals[0][1].base_id)
                if eng is not None and s_is_bool(res_val):
                    st.path_cond.append(SBinOp("eq", res_val, eng, width=1))
        for cl in spec.of_kind("counts"):
            if isinstance(cl.expr, spec_mod.Ref) and cl.expr.name == "size" and arg_vals and arg_vals[0][1]:
                bid = arg_vals[0][1].base_id
                if bid not in st.sizes:
                    st.sizes[bid] = self._fresh_bv(f"size_{bid}", 64, signed=False)
                sz = st.sizes[bid]
                st.path_cond.append(SBinOp("eq", s_zext(res_val, 64), sz, width=1))

        for cl in spec.of_kind("derives"):
            bid = self._resolve_arg_base(cl.expr, arg_vals, callee_spec=spec)
            if bid:
                gen = st.generations.get(bid, 0)
                if isinstance(ret_ty, PtrType):
                    st.path_cond.append(SBinOp("ne", res_val, SBVVal(0, self.ptr_width), width=1))
                res_meta = PtrMeta(base_id=f"derived:{bid}", offset=SBVVal(0, self.ptr_width), nonnull=True, derived_from=(bid, gen))

        if std_entry is not None and isinstance(ret_ty, PtrType) and res_meta is None:
            st.path_cond.append(SBinOp("ne", res_val, SBVVal(0, self.ptr_width), width=1))
            res_meta = PtrMeta(base_id="stdlib:ref", offset=SBVVal(0, self.ptr_width), nonnull=True)

        for cl in spec.of_kind("invalidates"):
            bid = self._resolve_arg_base(cl.expr, arg_vals, callee_spec=spec)
            if bid:
                st.generations[bid] = st.generations.get(bid, 0) + 1

        mod_clauses = spec.of_kind("modifies")
        if mod_clauses:
            for mcl in mod_clauses:
                self._apply_modifies(mcl.expr, arg_vals, st, callee_spec=spec)
        elif not any(spec.of_kind(k) for k in ("acquires", "releases", "frees", "allocates", "returns", "counts", "sets", "clears")):
            for _, am in arg_vals:
                if am is not None:
                    self._havoc_base(am.base_id, st)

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
            st.mem_arrays[base_id] = (elem_w, SArrayVar(f"mod_arr_{self._fresh_counter}", elem_w))
        if base_id in st.scalar_mem:
            st.scalar_mem[base_id] = self._fresh_bv("mod_mem", s_width(st.scalar_mem[base_id]))

    def _apply_modifies(self, expr: spec_mod.Expr, arg_vals: list[tuple[SVal, PtrMeta | None]], st: State, callee_spec: spec_mod.FunctionSpec | None = None) -> None:
        if isinstance(expr, spec_mod.Range):
            bid = self._resolve_arg_base(expr.base, arg_vals, callee_spec=callee_spec)
            if bid and bid in st.mem_arrays:
                elem_w, old_arr = st.mem_arrays[bid]
                lo = s_trunc(self._eval_spec_int(expr.low, st, self._cur_func, call_args=arg_vals, callee_spec=callee_spec), self.ptr_width)
                hi = s_trunc(self._eval_spec_int(expr.high, st, self._cur_func, call_args=arg_vals, callee_spec=callee_spec), self.ptr_width)
                self._fresh_counter += 1
                fresh_arr = SArrayVar(f"mod_rng_{self._fresh_counter}", elem_w)
                st.mem_arrays[bid] = (elem_w, SArrayRangeHavoc(old_arr, fresh_arr, lo, hi))
            return
        bid = self._resolve_arg_base(expr, arg_vals, callee_spec=callee_spec)
        if bid:
            self._havoc_base(bid, st)

    def _resolve_arg_base(self, expr: spec_mod.Expr, arg_vals: list[tuple[SVal, PtrMeta | None]], callee_spec: spec_mod.FunctionSpec | None = None) -> str | None:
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

    def _resolve_lock_name(self, expr: spec_mod.Expr, arg_vals: list[tuple[SVal, PtrMeta | None]]) -> str:
        if isinstance(expr, spec_mod.Ref):
            if expr.name == "this" and arg_vals and arg_vals[0][1]:
                return arg_vals[0][1].base_id.removeprefix("global:").removeprefix("slot:").removeprefix("param:")
            if expr.name.startswith("arg") and expr.name[3:].isdigit():
                idx = int(expr.name[3:])
                if idx < len(arg_vals) and arg_vals[idx][1]:
                    return arg_vals[idx][1].base_id.removeprefix("global:").removeprefix("slot:").removeprefix("param:")
            return expr.name
        return "lock"

    def _resolve_release_name(self, expr: spec_mod.Expr, arg_vals: list[tuple[SVal, PtrMeta | None]], st: State) -> str:
        if isinstance(expr, spec_mod.Ref) and expr.name == "owned":
            if arg_vals and arg_vals[0][1] and arg_vals[0][1].base_id in st.owns:
                return st.owns[arg_vals[0][1].base_id][1]
        return self._resolve_lock_name(expr, arg_vals)

    def _resolve_free_target(self, expr: spec_mod.Expr, arg_vals: list[tuple[SVal, PtrMeta | None]], st: State) -> str | None:
        if isinstance(expr, spec_mod.Ref) and expr.name == "owned":
            if arg_vals and arg_vals[0][1] and arg_vals[0][1].base_id in st.owns:
                return st.owns[arg_vals[0][1].base_id][1]
        return self._resolve_arg_base(expr, arg_vals)

    def _to_bool(self, val: SVal) -> SVal:
        if s_is_bool(val):
            return val
        return SBinOp("ne", val, SBVVal(0, s_width(val)), width=1)

    def _to_spec_bv(self, val: SVal) -> SVal:
        if s_is_bool(val):
            return SIte(val, SBVVal(1, SPEC_BV_WIDTH), SBVVal(0, SPEC_BV_WIDTH))
        if s_width(val) < SPEC_BV_WIDTH:
            return s_sext(val, SPEC_BV_WIDTH)
        return val

    def _eval_spec_bool(self, expr: spec_mod.Expr, st: State, func: Func, result_val: SVal | None = None, result_name: str | None = None, call_args: list[tuple[SVal, PtrMeta | None]] | None = None, env_bind: dict[str, SVal] | None = None, callee_spec: spec_mod.FunctionSpec | None = None) -> SVal:
        return self._to_bool(self._eval_spec(expr, st, func, result_val, result_name, call_args, env_bind, callee_spec))

    def _eval_spec_int(self, expr: spec_mod.Expr, st: State, func: Func, result_val: SVal | None = None, result_name: str | None = None, call_args: list[tuple[SVal, PtrMeta | None]] | None = None, env_bind: dict[str, SVal] | None = None, callee_spec: spec_mod.FunctionSpec | None = None) -> SVal:
        return self._to_spec_bv(self._eval_spec(expr, st, func, result_val, result_name, call_args, env_bind, callee_spec))

    def _eval_spec(self, expr: spec_mod.Expr, st: State, func: Func, result_val: SVal | None = None, result_name: str | None = None, call_args: list[tuple[SVal, PtrMeta | None]] | None = None, env_bind: dict[str, SVal] | None = None, callee_spec: spec_mod.FunctionSpec | None = None) -> SVal:
        bind = env_bind or {}

        if isinstance(expr, spec_mod.Num):
            return SBVVal(expr.value, SPEC_BV_WIDTH)
        if isinstance(expr, spec_mod.Real):
            return SFPVal(expr.value, 64)
        if isinstance(expr, spec_mod.Ref):
            name = expr.name
            if name in bind:
                return bind[name]
            if name == "true":
                return SBoolVal(True)
            if name == "false":
                return SBoolVal(False)
            if name == "nullptr":
                return SBVVal(0, self.ptr_width)
            if (name == "result" or (result_name and name == result_name)) and result_val is not None:
                return result_val
            if call_args is not None:
                if name == "this" and call_args:
                    return call_args[0][0]
                if name.startswith("arg") and name[3:].isdigit():
                    idx = int(name[3:])
                    if idx < len(call_args):
                        av = call_args[idx][0]
                        if s_width(av) == 64:
                            return s_zext(av, SPEC_BV_WIDTH)
                        return av
                if callee_spec and name in callee_spec.param_names:
                    idx = callee_spec.param_names.index(name)
                    if idx < len(call_args):
                        return call_args[idx][0]
            consts = self.env.constants()
            if name in consts:
                return SBVVal(consts[name], SPEC_BV_WIDTH)
            for p in func.params:
                if p.name == name and p.reg in st.regs:
                    return st.regs[p.reg][1]
            if name in st.slots:
                return st.slots[name][1]
            if name in st.globals_val:
                return st.globals_val[name][1]
            return SVar(f"spec_{name}", "int", SPEC_BV_WIDTH)

        if isinstance(expr, spec_mod.Unary):
            op = expr.op
            v = self._eval_spec(expr.operand, st, func, result_val, result_name, call_args, bind, callee_spec)
            if op == "-":
                return SUnOp("fp_neg", v, width=s_width(v)) if s_is_fp(v) else SUnOp("neg", self._to_spec_bv(v), width=SPEC_BV_WIDTH)
            if op == "+":
                return v
            if op == "¬":
                return s_not(self._to_bool(v))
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
                return self._fresh_bv("deref", SPEC_BV_WIDTH)

        if isinstance(expr, spec_mod.Binary):
            op = expr.op
            if op == "×":
                return s_and(
                    self._eval_spec_bool(expr.lhs, st, func, result_val, result_name, call_args, bind, callee_spec),
                    self._eval_spec_bool(expr.rhs, st, func, result_val, result_name, call_args, bind, callee_spec),
                )
            if op == "∨":
                return s_or(
                    self._eval_spec_bool(expr.lhs, st, func, result_val, result_name, call_args, bind, callee_spec),
                    self._eval_spec_bool(expr.rhs, st, func, result_val, result_name, call_args, bind, callee_spec),
                )
            if op == "→":
                return s_implies(
                    self._eval_spec_bool(expr.lhs, st, func, result_val, result_name, call_args, bind, callee_spec),
                    self._eval_spec_bool(expr.rhs, st, func, result_val, result_name, call_args, bind, callee_spec),
                )
            lv = self._eval_spec(expr.lhs, st, func, result_val, result_name, call_args, bind, callee_spec)
            rv = self._eval_spec(expr.rhs, st, func, result_val, result_name, call_args, bind, callee_spec)
            if s_is_fp(lv) or s_is_fp(rv):
                fop_map = {"≡": "feq", "≢": "fne", "<": "flt", "≤": "fle", ">": "fgt", "≥": "fge"}
                if op in fop_map:
                    return SBinOp(fop_map[op], lv, rv, width=1)
            if s_width(lv) == s_width(rv) and not s_is_bool(lv) and op in ("≡", "≢"):
                return SBinOp("eq" if op == "≡" else "ne", lv, rv, width=1)
            lb = self._to_spec_bv(lv)
            rb = self._to_spec_bv(rv)
            cmp_map = {"≡": "eq", "≢": "ne", "<": "slt", "≤": "sle", ">": "sgt", "≥": "sge"}
            if op in cmp_map:
                return SBinOp(cmp_map[op], lb, rb, width=1)
            arith_map = {"+": "add", "-": "sub", "*": "mul", "/": "sdiv", "%": "srem", "<<": "shl", ">>": "ashr"}
            if op in arith_map:
                return SBinOp(arith_map[op], lb, rb, width=SPEC_BV_WIDTH)

        if isinstance(expr, spec_mod.Cond):
            c = self._eval_spec_bool(expr.cond, st, func, result_val, result_name, call_args, bind, callee_spec)
            t = self._eval_spec(expr.then, st, func, result_val, result_name, call_args, bind, callee_spec)
            e = self._eval_spec(expr.otherwise, st, func, result_val, result_name, call_args, bind, callee_spec)
            if s_is_bool(t) and s_is_bool(e):
                return SIte(c, t, e)
            return SIte(c, self._to_spec_bv(t), self._to_spec_bv(e))

        if isinstance(expr, spec_mod.Let):
            v = self._eval_spec(expr.value, st, func, result_val, result_name, call_args, bind, callee_spec)
            nb = dict(bind)
            nb[expr.name] = v
            return self._eval_spec(expr.body, st, func, result_val, result_name, call_args, nb, callee_spec)

        if isinstance(expr, spec_mod.Index):
            idx = s_trunc(self._eval_spec_int(expr.index, st, func, result_val, result_name, call_args, bind, callee_spec), self.ptr_width)
            if isinstance(expr.base, spec_mod.Ref):
                bname = expr.base.name
                bid = f"slot:{bname}" if f"slot:{bname}" in st.mem_arrays else f"param:{bname}"
                if bid in st.mem_arrays:
                    return SArraySelect(st.mem_arrays[bid][1], idx)
            return self._fresh_bv("idx", SPEC_BV_WIDTH)

        if isinstance(expr, spec_mod.Call):
            cname = expr.name
            args = [self._eval_spec(a, st, func, result_val, result_name, call_args, bind, callee_spec) for a in expr.args]
            if cname == "abs" and len(args) == 1:
                x = self._to_spec_bv(args[0])
                return SIte(SBinOp("slt", x, SBVVal(0, SPEC_BV_WIDTH), width=1), SUnOp("neg", x, width=SPEC_BV_WIDTH), x)
            if cname == "min" and len(args) == 2:
                a, b = self._to_spec_bv(args[0]), self._to_spec_bv(args[1])
                return SIte(SBinOp("sle", a, b, width=1), a, b)
            if cname == "max" and len(args) == 2:
                a, b = self._to_spec_bv(args[0]), self._to_spec_bv(args[1])
                return SIte(SBinOp("sge", a, b, width=1), a, b)
            if cname == "cond" and len(args) == 3:
                c = self._to_bool(args[0])
                if s_is_bool(args[1]) and s_is_bool(args[2]):
                    return SIte(c, args[1], args[2])
                return SIte(c, self._to_spec_bv(args[1]), self._to_spec_bv(args[2]))
            if cname == "isnan" and len(args) == 1:
                return SUnOp("fp_isnan", args[0], width=1)
            if cname == "isinf" and len(args) == 1:
                return SUnOp("fp_isinf", args[0], width=1)
            if cname == "isfinite" and len(args) == 1:
                return SUnOp("fp_isfinite", args[0], width=1)
            if cname == "engaged" and len(expr.args) == 1:
                bid = self._resolve_arg_base(expr.args[0], call_args or [])
                if bid and bid in st.engaged:
                    return st.engaged[bid]
                if isinstance(expr.args[0], spec_mod.Ref) and f"param:{expr.args[0].name}" in st.engaged:
                    return st.engaged[f"param:{expr.args[0].name}"]
            if cname == "size" and len(expr.args) == 1:
                bid = self._resolve_arg_base(expr.args[0], call_args or [])
                if bid and bid in st.sizes:
                    return s_zext(st.sizes[bid], SPEC_BV_WIDTH)
                if isinstance(expr.args[0], spec_mod.Ref) and f"param:{expr.args[0].name}" in st.sizes:
                    return s_zext(st.sizes[f"param:{expr.args[0].name}"], SPEC_BV_WIDTH)

        return SBoolVal(True)
