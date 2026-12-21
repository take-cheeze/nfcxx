"""Path B IR types, preserving signedness and bit width."""

from __future__ import annotations

from dataclasses import dataclass

from .sexp import Atom, Str


class Type:
    """Base class for Path B IR types."""


@dataclass(frozen=True)
class IntType(Type):
    signed: bool
    width: int

    def __str__(self) -> str:
        prefix = "s" if self.signed else "u"
        return f"{prefix}{self.width}"

    @property
    def min_value(self) -> int:
        return -(1 << (self.width - 1)) if self.signed else 0

    @property
    def max_value(self) -> int:
        if self.signed:
            return (1 << (self.width - 1)) - 1
        return (1 << self.width) - 1


@dataclass(frozen=True)
class BoolType(Type):
    def __str__(self) -> str:
        return "bool"


@dataclass(frozen=True)
class VoidType(Type):
    def __str__(self) -> str:
        return "void"


@dataclass(frozen=True)
class FloatType(Type):
    name: str
    width: int

    def __str__(self) -> str:
        return self.name


@dataclass(frozen=True)
class PtrType(Type):
    pointee: Type

    def __str__(self) -> str:
        return f"ptr<{self.pointee}>"


@dataclass(frozen=True)
class ArrayType(Type):
    element: Type
    count: int | None

    def __str__(self) -> str:
        cnt = "?" if self.count is None else str(self.count)
        return f"array<{self.element} x {cnt}>"


@dataclass(frozen=True)
class StructType(Type):
    name: str

    def __str__(self) -> str:
        return f"struct {self.name}"


@dataclass(frozen=True)
class UnionType(Type):
    name: str

    def __str__(self) -> str:
        return f"union {self.name}"


@dataclass(frozen=True)
class OpaqueType(Type):
    text: str

    def __str__(self) -> str:
        return self.text


_DEFAULT_LAYOUT = {
    "short": 2,
    "int": 4,
    "long": 8,
    "long_long": 8,
    "pointer": 8,
    "float": 4,
    "double": 8,
    "long_double": 16,
}


def parse_type(sexp, layout: dict[str, int] | None = None) -> Type:
    """Convert a Path B IR type s-expression into a `Type`."""
    lay = layout or _DEFAULT_LAYOUT
    if isinstance(sexp, Atom):
        name = str(sexp)
        if name == "bool":
            return BoolType()
        if name == "void":
            return VoidType()
        if name in ("char", "signed_char"):
            return IntType(signed=(name != "unsigned_char"), width=8)
        if name == "unsigned_char":
            return IntType(signed=False, width=8)
        if name == "short":
            return IntType(signed=True, width=lay.get("short", 2) * 8)
        if name == "unsigned_short":
            return IntType(signed=False, width=lay.get("short", 2) * 8)
        if name == "int":
            return IntType(signed=True, width=lay.get("int", 4) * 8)
        if name == "unsigned_int":
            return IntType(signed=False, width=lay.get("int", 4) * 8)
        if name == "long":
            return IntType(signed=True, width=lay.get("long", 8) * 8)
        if name == "unsigned_long":
            return IntType(signed=False, width=lay.get("long", 8) * 8)
        if name == "long_long":
            return IntType(signed=True, width=lay.get("long_long", 8) * 8)
        if name == "unsigned_long_long":
            return IntType(signed=False, width=lay.get("long_long", 8) * 8)
        if name == "__int128":
            return IntType(signed=True, width=128)
        if name == "unsigned___int128":
            return IntType(signed=False, width=128)
        if name == "float":
            return FloatType("float", lay.get("float", 4) * 8)
        if name == "double":
            return FloatType("double", lay.get("double", 8) * 8)
        if name == "long_double":
            return FloatType("long_double", lay.get("long_double", 16) * 8)
        if name == "nullptr_t":
            return PtrType(VoidType())
        return OpaqueType(name)

    if isinstance(sexp, list) and sexp:
        head = str(sexp[0])
        if head in ("const", "volatile") and len(sexp) == 2:
            return parse_type(sexp[1], lay)
        if head == "byval" and len(sexp) >= 2:
            return PtrType(parse_type(sexp[1], lay))
        if head == "ptr" and len(sexp) == 2:
            return PtrType(parse_type(sexp[1], lay))
        if head == "array" and len(sexp) == 3:
            cnt = None if str(sexp[1]) == "?" else int(str(sexp[1]))
            return ArrayType(parse_type(sexp[2], lay), cnt)
        if head == "struct" and len(sexp) >= 2:
            n = sexp[1].value if isinstance(sexp[1], Str) else str(sexp[1])
            return StructType(n)
        if head == "union" and len(sexp) >= 2:
            n = sexp[1].value if isinstance(sexp[1], Str) else str(sexp[1])
            return UnionType(n)
        if head == "fn":
            return OpaqueType("fn")
        if head == "vec" and len(sexp) >= 3:
            return OpaqueType(f"vec({sexp[1]}, {sexp[2]})")
    return OpaqueType(str(sexp))


def type_size(ty: Type, layout: dict[str, int] | None = None) -> int:
    """Best-effort byte size of a type."""
    lay = layout or _DEFAULT_LAYOUT
    if isinstance(ty, BoolType):
        return 1
    if isinstance(ty, IntType):
        return max(1, ty.width // 8)
    if isinstance(ty, FloatType):
        return max(1, ty.width // 8)
    if isinstance(ty, PtrType):
        return lay.get("pointer", 8)
    if isinstance(ty, ArrayType) and ty.count is not None:
        return ty.count * type_size(ty.element, lay)
    return lay.get("pointer", 8)
