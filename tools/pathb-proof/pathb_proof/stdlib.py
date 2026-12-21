"""Built-in contracts for C++ standard library functions (matched by Itanium mangled name)."""

from __future__ import annotations

import re
from dataclasses import dataclass

from . import spec as spec_mod


@dataclass
class StdEntry:
    pattern: re.Pattern[str]
    name: str
    clauses: list[tuple[str, str]]
    qualifier: str = ""
    note: str = ""
    result_label: str = ""


def _entry(
    pattern: str,
    name: str,
    clauses: list[tuple[str, str]],
    note: str = "",
    result_label: str = "",
    qualifier: str = "",
) -> StdEntry:
    return StdEntry(re.compile(pattern), name, clauses, qualifier, note, result_label)


_LOCKABLE = r"(?:mutex|timed_mutex|recursive_mutex|recursive_timed_mutex|shared_mutex|shared_timed_mutex)"

ENTRIES: list[StdEntry] = [
    # --- std::mutex & friends ---
    _entry(
        rf"^_ZNSt(?:3__1)?\d*{_LOCKABLE}4lockEv$",
        "std::mutex::lock",
        [("acquires", "this")],
        "acquires the mutex",
    ),
    _entry(
        rf"^_ZNSt(?:3__1)?\d*{_LOCKABLE}6unlockEv$",
        "std::mutex::unlock",
        [("releases", "this")],
        "requires the caller to hold the mutex",
    ),
    # --- RAII lock guards ---
    _entry(
        r"^_ZNSt(?:3__1)?\d*(?:lock_guard|scoped_lock)I.*C[12]",
        "std::lock_guard",
        [("acquires", "arg1"), ("owns", "arg1")],
        "acquires mutex on construction, releases on destruction",
    ),
    _entry(
        r"^_ZNSt(?:3__1)?\d*(?:lock_guard|scoped_lock)I.*D[012]",
        "std::lock_guard::~lock_guard",
        [("releases", "owned")],
        "",
    ),
    _entry(
        r"^_ZNSt(?:3__1)?\d*unique_lockI.*C[12]",
        "std::unique_lock",
        [("acquires", "arg1"), ("owns", "arg1")],
        "acquires mutex on construction, releases on destruction",
    ),
    _entry(
        r"^_ZNSt(?:3__1)?\d*unique_lockI.*D[012]",
        "std::unique_lock::~unique_lock",
        [("releases", "owned")],
        "",
    ),
    # --- operator new / delete ---
    _entry(
        r"^_Znw[mj]$",
        "operator new",
        [("allocates", "result")],
        "allocated storage must be released with operator delete",
        "storage allocated by new",
        "[single]",
    ),
    _entry(
        r"^_Zna[mj]$",
        "operator new[]",
        [("allocates", "result")],
        "allocated storage must be released with operator delete[]",
        "storage allocated by new[]",
        "[array]",
    ),
    _entry(
        r"^_ZdlPv(?:[mj]|St11align_val_t.*)?$",
        "operator delete",
        [("frees", "arg0")],
        "",
        "",
        "[single]",
    ),
    _entry(
        r"^_ZdaPv(?:[mj]|St11align_val_t.*)?$",
        "operator delete[]",
        [("frees", "arg0")],
        "",
        "",
        "[array]",
    ),
    _entry(
        r"^_ZNSt(?:3__1)?\d*unique_ptrI.*C[12]",
        "std::unique_ptr",
        [("owns", "arg1")],
        "takes ownership of pointer, frees on destruction",
    ),
    _entry(
        r"^_ZNSt(?:3__1)?\d*unique_ptrI.*D[012]",
        "std::unique_ptr::~unique_ptr",
        [("frees", "owned")],
        "",
    ),
    # --- std::optional / std::expected ---
    _entry(
        r"^_ZN[KR]*St(?:3__1)?\d*(?:optional|expected|__optional_storage_base)I.*E(?:cvb|9has_value)",
        "std::optional::has_value",
        [("returns", "engaged")],
        "returns whether a value is held",
    ),
    _entry(
        r"^_ZN[KR]*St(?:3__1)?\d*(?:optional|expected)I.*Ede",
        "std::optional::operator*",
        [("requires", "engaged this")],
        "dereferencing an empty optional is undefined behaviour",
    ),
    _entry(
        r"^_ZN[KR]*St(?:3__1)?\d*(?:optional|expected)I.*Ept",
        "std::optional::operator->",
        [("requires", "engaged this")],
        "dereferencing an empty optional is undefined behaviour",
    ),
    _entry(
        r"^_ZNSt(?:3__1)?\d*(?:optional|expected)I.*EC[12]Ev$",
        "std::optional::optional()",
        [("clears", "engaged")],
        "constructs empty optional",
    ),
    _entry(
        r"^_ZNSt(?:3__1)?\d*optionalI.*E5reset",
        "std::optional::reset",
        [("clears", "engaged")],
        "",
    ),
    _entry(
        r"^_ZNSt(?:3__1)?\d*optionalI.*E7emplace",
        "std::optional::emplace",
        [("sets", "engaged")],
        "",
    ),
    _entry(
        r"^_ZN[KR]*St(?:3__1)?\d*(?:optional|expected|__optional_storage_base)I.*E5value",
        "std::optional::value",
        [("throws", "¬ engaged this")],
        "throws std::bad_optional_access when empty",
    ),
    # --- contiguous sequences ---
    _entry(
        r"^_ZNK?St(?:3__1)?\d*(?:vector|array|span|basic_string|basic_string_view)I.*E4size",
        "std::vector::size",
        [("counts", "size")],
        "returns element count",
    ),
    _entry(
        r"^_ZNK?St(?:3__1)?\d*(?:vector|array|span|basic_string|basic_string_view)I.*Eix",
        "std::vector::operator[]",
        [("requires", "arg1 < size this"), ("derives", "this")],
        "out-of-bounds subscript is UB; returned reference is invalidated on mutation",
    ),
    _entry(
        r"^_ZNK?St(?:3__1)?\d*(?:vector|basic_string)I.*E(?:5front|4back|4data|5begin|3end)",
        "std::vector::front / back / data / begin / end",
        [("derives", "this")],
        "returned reference/iterator is invalidated on mutation",
    ),
    _entry(
        r"^_ZNSt(?:3__1)?\d*(?:vector|basic_string)I.*E"
        r"(?:9push_back|12emplace_back|6insert|5erase|5clear|6resize|7reserve|6assign)",
        "std::vector::push_back / insert / erase / ...",
        [("invalidates", "this")],
        "may reallocate and invalidate references/iterators",
    ),
    _entry(
        r"^_ZNK?St(?:3__1)?\d*(?:vector|array|basic_string)I.*E2at",
        "std::vector::at",
        [("throws", "size this ≤ arg1"), ("derives", "this")],
        "throws std::out_of_range when out of bounds",
    ),
]


def lookup(mangled: str) -> tuple[spec_mod.FunctionSpec, StdEntry] | None:
    for entry in ENTRIES:
        if entry.pattern.search(mangled):
            clauses: list[spec_mod.Clause] = []
            for kind, body in entry.clauses:
                expr = spec_mod.Parser(spec_mod.tokenize(body)).parse_expr()
                clauses.append(
                    spec_mod.Clause(
                        kind=kind,
                        expr=expr,
                        source=body,
                        origin="stdlib",
                        qualifier=entry.qualifier,
                    )
                )
            fs = spec_mod.FunctionSpec(
                name=entry.name,
                params=[],
                return_type=None,
                clauses=clauses,
            )
            return fs, entry
    return None
