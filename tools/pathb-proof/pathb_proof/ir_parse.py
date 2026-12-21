"""Parse Path B IR s-expressions into a structured Module."""

from __future__ import annotations

import re
from dataclasses import dataclass, field

from .sexp import Atom, Str, Sym, parse_sexps
from .types import PtrType, Type, parse_type


@dataclass
class GlobalVar:
    name: str
    ty: Type
    size: int
    align: int
    is_static: bool = False
    is_extern: bool = False
    is_const: bool = False
    annotations: list[str] = field(default_factory=list)


@dataclass
class FnDecl:
    name: str
    demangled: str
    is_noexcept: bool = False
    annotations: list[str] = field(default_factory=list)


@dataclass
class Param:
    reg: str
    name: str
    ty: Type
    is_nonnull: bool = False


@dataclass
class Slot:
    name: str
    ty: Type
    size: int
    align: int


@dataclass
class Func:
    name: str
    demangled: str
    ret_type: Type
    params: list[Param]
    slots: dict[str, Slot]
    body: list
    annotations: list[str] = field(default_factory=list)
    is_noexcept: bool = False
    is_static: bool = False
    is_weak: bool = False


@dataclass
class Module:
    source_name: str
    layout: dict[str, int]
    globals: dict[str, GlobalVar] = field(default_factory=dict)
    functions: dict[str, Func] = field(default_factory=dict)
    fn_decls: dict[str, FnDecl] = field(default_factory=dict)


def demangle(name: str) -> str:
    """Minimal Itanium C++ name demangler for function names."""
    if not name.startswith("_Z"):
        return name
    rest = name[2:]
    if rest.startswith("N"):
        rest = rest[1:]
        while rest and rest[0] in "KVR":
            rest = rest[1:]
        parts: list[str] = []
        while rest and not rest.startswith("E"):
            if rest[0] == "I":
                # Skip template args crudely.
                depth = 1
                idx = 1
                while idx < len(rest) and depth > 0:
                    if rest[idx] in "IN":
                        depth += 1
                    elif rest[idx] == "E":
                        depth -= 1
                    idx += 1
                rest = rest[idx:]
                continue
            m = re.match(r"(\d+)", rest)
            if not m:
                if rest.startswith("C1") or rest.startswith("C2"):
                    if parts:
                        parts.append(parts[-1])
                    rest = rest[2:]
                    continue
                if rest.startswith("D0") or rest.startswith("D1") or rest.startswith("D2"):
                    if parts:
                        parts.append("~" + parts[-1])
                    rest = rest[2:]
                    continue
                if rest.startswith("ix"):
                    parts.append("operator[]")
                    rest = rest[2:]
                    continue
                break
            length = int(m.group(1))
            start = m.end()
            parts.append(rest[start : start + length])
            rest = rest[start + length :]
        if parts:
            return "::".join(parts)
    m = re.match(r"(\d+)(.+)", rest)
    if m:
        length = int(m.group(1))
        body = m.group(2)
        if len(body) >= length:
            return body[:length]
    return name


def parse_module(ir_text: str) -> Module:
    forms = parse_sexps(ir_text)
    source_name = ""
    layout: dict[str, int] = {
        "short": 2,
        "int": 4,
        "long": 8,
        "long_long": 8,
        "pointer": 8,
        "float": 4,
        "double": 8,
        "long_double": 16,
    }
    globals_map: dict[str, GlobalVar] = {}
    functions_map: dict[str, Func] = {}
    fn_decls_map: dict[str, FnDecl] = {}

    for form in forms:
        if not isinstance(form, list) or not form:
            continue
        head = str(form[0])
        if head == "ir-module":
            if len(form) >= 2 and isinstance(form[1], Str):
                source_name = form[1].value
            for sub in form[2:]:
                if isinstance(sub, list) and sub and str(sub[0]) == "layout":
                    for item in sub[1:]:
                        if isinstance(item, list) and len(item) == 2:
                            layout[str(item[0])] = int(str(item[1]))
        elif head == "global":
            gv = _parse_global(form, layout)
            if gv:
                globals_map[gv.name] = gv
        elif head == "function":
            fn = _parse_function(form, layout)
            if fn:
                functions_map[fn.name] = fn
        elif head == "fn-decl":
            fd = _parse_fn_decl(form)
            if fd:
                fn_decls_map[fd.name] = fd

    return Module(
        source_name=source_name,
        layout=layout,
        globals=globals_map,
        functions=functions_map,
        fn_decls=fn_decls_map,
    )


def _parse_global(form: list, layout: dict[str, int]) -> GlobalVar | None:
    if len(form) < 5:
        return None
    name = form[1].value if isinstance(form[1], Str) else str(form[1])
    raw_ty = form[2]
    is_const = isinstance(raw_ty, list) and raw_ty and str(raw_ty[0]) == "const"
    ty = parse_type(raw_ty, layout)
    size = int(str(form[3])) if str(form[3]).isdigit() else 0
    align = int(str(form[4])) if str(form[4]).isdigit() else 1
    is_static = False
    is_extern = False
    annotations: list[str] = []
    for item in form[5:]:
        if isinstance(item, list) and item:
            tag = str(item[0])
            if tag == "static":
                is_static = True
            elif tag == "extern":
                is_extern = True
            elif tag == "annotate" and len(item) >= 2 and isinstance(item[1], Str):
                annotations.append(item[1].value)
    return GlobalVar(
        name=name,
        ty=ty,
        size=size,
        align=align,
        is_static=is_static,
        is_extern=is_extern,
        is_const=is_const,
        annotations=annotations,
    )


def _parse_fn_decl(form: list) -> FnDecl | None:
    if len(form) < 2:
        return None
    name = form[1].value if isinstance(form[1], Str) else str(form[1])
    is_noexcept = False
    annotations: list[str] = []
    for item in form[2:]:
        if isinstance(item, list) and item:
            tag = str(item[0])
            if tag == "noexcept":
                is_noexcept = True
            elif tag == "annotate" and len(item) >= 2 and isinstance(item[1], Str):
                annotations.append(item[1].value)
    return FnDecl(name=name, demangled=demangle(name), is_noexcept=is_noexcept, annotations=annotations)


def _parse_function(form: list, layout: dict[str, int]) -> Func | None:
    if len(form) < 2:
        return None
    name = form[1].value if isinstance(form[1], Str) else str(form[1])
    ret_type: Type = parse_type(Atom("void"), layout)
    params: list[Param] = []
    slots: dict[str, Slot] = {}
    body: list = []
    annotations: list[str] = []
    is_noexcept = False
    is_static = False
    is_weak = False
    nonnull_indices: set[int] = set()

    for item in form[2:]:
        if not isinstance(item, list) or not item:
            continue
        tag = str(item[0])
        if tag == "ret" and len(item) >= 2:
            ret_type = parse_type(item[1], layout)
        elif tag == "params":
            for p in item[1:]:
                if isinstance(p, list) and len(p) >= 4 and str(p[0]) == "param":
                    reg = str(p[1])
                    pname = p[2].value if isinstance(p[2], Str) else str(p[2])
                    pty = parse_type(p[3], layout)
                    params.append(Param(reg=reg, name=pname, ty=pty))
        elif tag == "noexcept":
            is_noexcept = True
        elif tag == "static":
            is_static = True
        elif tag in ("weak", "weak attr"):
            is_weak = True
        elif tag == "annotate" and len(item) >= 2 and isinstance(item[1], Str):
            annotations.append(item[1].value)
        elif tag == "param-nonnull" and len(item) >= 2:
            nonnull_indices.add(int(str(item[1])))
        elif tag == "slot" and len(item) >= 5:
            sname = item[1].value if isinstance(item[1], Str) else str(item[1])
            sty = parse_type(item[2], layout)
            ssize = int(str(item[3])) if str(item[3]).isdigit() else 0
            salign = int(str(item[4])) if str(item[4]).isdigit() else 1
            slots[sname] = Slot(name=sname, ty=sty, size=ssize, align=salign)
        elif tag in ("unchecked", "used", "noinline", "always-inline", "section", "sret", "eh-noexcept", "eh-pad", "eh-tables"):
            continue
        else:
            body.append(item)

    for idx in nonnull_indices:
        if 0 <= idx < len(params):
            params[idx].is_nonnull = True

    return Func(
        name=name,
        demangled=demangle(name),
        ret_type=ret_type,
        params=params,
        slots=slots,
        body=body,
        annotations=annotations,
        is_noexcept=is_noexcept,
        is_static=is_static,
        is_weak=is_weak,
    )
