"""Contract specification parser for `.proof` files and in-source annotations."""

from __future__ import annotations

import re
from dataclasses import dataclass, field


class Expr:
    pass


@dataclass
class Num(Expr):
    value: int


@dataclass
class Real(Expr):
    value: float


@dataclass
class Ref(Expr):
    name: str


@dataclass
class Unary(Expr):
    op: str
    operand: Expr


@dataclass
class Binary(Expr):
    op: str
    lhs: Expr
    rhs: Expr


@dataclass
class Cond(Expr):
    cond: Expr
    then: Expr
    otherwise: Expr


@dataclass
class Lambda(Expr):
    param: str
    body: Expr


@dataclass
class Let(Expr):
    name: str
    value: Expr
    body: Expr


@dataclass
class Index(Expr):
    base: Expr
    index: Expr


@dataclass
class Range(Expr):
    base: Expr
    low: Expr
    high: Expr


@dataclass
class Call(Expr):
    name: str
    args: list[Expr]


@dataclass
class Clause:
    kind: str  # requires / ensures / invariant / assume / ...
    expr: Expr
    label: str | None = None
    source: str = ""
    line: int = 0
    result_name: str | None = None
    origin: str = "spec-file"
    qualifier: str = ""


@dataclass
class FunctionSpec:
    name: str
    params: list[tuple[str, str]]
    return_type: str | None
    clauses: list[Clause] = field(default_factory=list)
    unroll: int | None = None
    line: int = 0

    def of_kind(self, kind: str) -> list[Clause]:
        return [c for c in self.clauses if c.kind == kind]

    def invariants_for(self, loop_index: int) -> list[Clause]:
        return self._for_loop("invariant", loop_index)

    def decreases_for(self, loop_index: int) -> list[Clause]:
        return self._for_loop("decreases", loop_index)

    def _for_loop(self, kind: str, loop_index: int) -> list[Clause]:
        out = []
        for c in self.clauses:
            if c.kind != kind:
                continue
            if c.label is None or c.label == str(loop_index):
                out.append(c)
        return out

    @property
    def param_names(self) -> list[str]:
        return [name for _, name in self.params]


class SpecError(Exception):
    pass


_TOKEN_RE = re.compile(
    r"""
    (?P<ws>\s+)
  | (?P<comment>--[^\n]*|//[^\n]*|/\*.*?\*/)
  | (?P<real>\d+\.\d+(?:[eE][-+]?\d+)?)
  | (?P<number>0[xX][0-9a-fA-F]+|\d+)
  | (?P<ident>[A-Za-z_][A-Za-z_0-9']*)
  | (?P<op>
        <<|>>|<=|>=|==|!=|&&|\|\||->|\.\.|
        [≤≥≡≢∧∨¬→×λ]|
        [-+*/%<>!?:;,(){}=\[\].\\]
    )
    """,
    re.VERBOSE | re.DOTALL,
)

_NORMALIZE = {
    "==": "≡",
    "!=": "≢",
    "<=": "≤",
    ">=": "≥",
    "&&": "×",
    "∧": "×",
    "||": "∨",
    "!": "¬",
    "->": "→",
    "\\": "λ",
}


@dataclass
class Token:
    kind: str
    text: str
    line: int


def tokenize(text: str) -> list[Token]:
    tokens: list[Token] = []
    pos = 0
    line = 1
    while pos < len(text):
        m = _TOKEN_RE.match(text, pos)
        if m is None:
            raise SpecError(f"line {line}: unexpected character {text[pos]!r}")
        kind = m.lastgroup
        value = m.group()
        if kind in ("ws", "comment"):
            line += value.count("\n")
        else:
            if kind == "op":
                value = _NORMALIZE.get(value, value)
            tokens.append(Token(kind, value, line))
        pos = m.end()
    tokens.append(Token("eof", "", line))
    return tokens


_BINARY_LEVELS: list[tuple[str, ...]] = [
    ("→",),
    ("∨",),
    ("×",),
    ("≡", "≢", "≤", "<", "≥", ">"),
    ("<<", ">>"),
    ("+", "-"),
    ("*", "/", "%"),
]

_CLAUSE_KINDS = (
    "requires",
    "ensures",
    "invariant",
    "assume",
    "acquires",
    "releases",
    "allocates",
    "frees",
    "owns",
    "decreases",
    "modifies",
    "sets",
    "clears",
    "returns",
    "counts",
    "derives",
    "invalidates",
    "throws",
)


class Parser:
    def __init__(self, tokens: list[Token]):
        self.tokens = tokens
        self.pos = 0

    @property
    def current(self) -> Token:
        return self.tokens[self.pos]

    def at(self, text: str) -> bool:
        return self.current.text == text

    def accept(self, text: str) -> bool:
        if self.at(text):
            self.pos += 1
            return True
        return False

    def expect(self, text: str) -> Token:
        if not self.at(text):
            raise SpecError(f"line {self.current.line}: expected {text!r}, got {self.current.text!r}")
        tok = self.current
        self.pos += 1
        return tok

    def parse_file(self) -> list[FunctionSpec]:
        specs: list[FunctionSpec] = []
        while self.current.kind != "eof":
            specs.append(self.parse_function())
        return specs

    def parse_function(self) -> FunctionSpec:
        line = self.current.line
        if not (self.accept("fn") or self.accept("function")):
            raise SpecError(f"line {line}: expected `fn`")

        name_tok = self.current
        if name_tok.kind != "ident":
            raise SpecError(f"line {line}: expected function name")
        self.pos += 1
        name = name_tok.text

        params: list[tuple[str, str]] = []
        while self.at("("):
            self.expect("(")
            while not self.at(")"):
                pname_tok = self.current
                if pname_tok.kind != "ident":
                    raise SpecError(f"line {pname_tok.line}: expected parameter name")
                self.pos += 1
                self.expect(":")
                words: list[str] = []
                while not (self.at(")") or self.at(",")):
                    words.append(self.current.text)
                    self.pos += 1
                if not words:
                    raise SpecError(f"line {self.current.line}: expected parameter type")
                params.append((" ".join(words), pname_tok.text))
                if not self.accept(","):
                    break
            self.expect(")")

        return_type = None
        if self.accept("→"):
            words = []
            while self.current.kind == "ident" or self.current.text in ("*", "&"):
                words.append(self.current.text)
                self.pos += 1
            return_type = " ".join(words)

        spec = FunctionSpec(name=name, params=params, return_type=return_type, line=line)

        self.expect("{")
        while not self.at("}"):
            spec_line = self.current.line
            kind_tok = self.current
            if kind_tok.kind != "ident":
                raise SpecError(f"line {spec_line}: expected clause kind")
            kind = kind_tok.text
            self.pos += 1

            if kind == "unroll":
                num = self.current
                if num.kind != "number":
                    raise SpecError(f"line {spec_line}: expected unroll count")
                self.pos += 1
                spec.unroll = int(num.text, 0)
                self.accept(";")
                continue

            if kind not in _CLAUSE_KINDS:
                raise SpecError(f"line {spec_line}: unknown clause {kind!r}")

            label = None
            if kind in ("invariant", "decreases") and self.current.kind == "number":
                label = self.current.text
                self.pos += 1
                self.accept(":")

            self.expect("{")
            start = self.pos
            expr = self.parse_expr()
            source = " ".join(t.text for t in self.tokens[start : self.pos])
            self.expect("}")
            self.accept(";")
            spec.clauses.append(
                Clause(kind=kind, expr=expr, label=label, source=source, line=spec_line)
            )

        self.expect("}")
        return spec

    def parse_expr(self) -> Expr:
        if self.at("λ"):
            self.pos += 1
            names: list[str] = []
            while self.current.kind == "ident":
                names.append(self.current.text)
                self.pos += 1
            if not names:
                raise SpecError(f"line {self.current.line}: expected lambda parameter")
            self.expect(".")
            body = self.parse_expr()
            for pname in reversed(names):
                body = Lambda(pname, body)
            return body

        if self.at("let"):
            self.pos += 1
            name_tok = self.current
            if name_tok.kind != "ident":
                raise SpecError(f"line {name_tok.line}: expected let variable name")
            self.pos += 1
            if self.accept(":"):
                while not self.at("="):
                    self.pos += 1
            self.expect("=")
            value = self.parse_expr()
            if not self.accept("in"):
                raise SpecError(f"line {self.current.line}: expected `in`")
            return Let(name_tok.text, value, self.parse_expr())

        if self.at("if"):
            self.pos += 1
            cond = self.parse_expr()
            if not self.accept("then"):
                raise SpecError(f"line {self.current.line}: expected `then`")
            then = self.parse_expr()
            if not self.accept("else"):
                raise SpecError(f"line {self.current.line}: expected `else`")
            return Cond(cond, then, self.parse_expr())

        return self.parse_binary(0)

    def parse_binary(self, level: int) -> Expr:
        if level >= len(_BINARY_LEVELS):
            return self.parse_unary()
        ops = _BINARY_LEVELS[level]

        if ops == ("→",):
            lhs = self.parse_binary(level + 1)
            if self.current.kind == "op" and self.at("→"):
                self.pos += 1
                return Binary("→", lhs, self.parse_binary(level))
            return lhs

        node = self.parse_binary(level + 1)
        while self.current.kind == "op" and self.current.text in ops:
            op = self.current.text
            self.pos += 1
            node = Binary(op, node, self.parse_binary(level + 1))
        return node

    def parse_unary(self) -> Expr:
        tok = self.current
        if tok.kind == "op" and tok.text in ("-", "+", "¬", "*"):
            self.pos += 1
            return Unary(tok.text, self.parse_unary())
        return self.parse_application()

    def parse_application(self) -> Expr:
        head = self.parse_atom()
        args: list[Expr] = []
        while self._starts_atom():
            args.append(self.parse_atom())
        if not args:
            return head
        if isinstance(head, Ref):
            return Call(head.name, args)
        raise SpecError("function application head must be an identifier")

    def _starts_atom(self) -> bool:
        tok = self.current
        if tok.kind in ("number", "real"):
            return True
        if tok.kind == "ident":
            return tok.text not in ("in", "then", "else", "let", "if")
        return tok.kind == "op" and tok.text == "("

    def parse_atom(self) -> Expr:
        node = self.parse_atom_head()
        while self.at("["):
            self.expect("[")
            low = self.parse_expr()
            if self.accept(".."):
                high = self.parse_expr()
                self.expect("]")
                node = Range(node, low, high)
            else:
                self.expect("]")
                node = Index(node, low)
        return node

    def parse_atom_head(self) -> Expr:
        tok = self.current
        if tok.kind == "number":
            self.pos += 1
            return Num(int(tok.text, 0))
        if tok.kind == "real":
            self.pos += 1
            return Real(float(tok.text))
        if tok.kind == "ident":
            self.pos += 1
            return Ref(tok.text)
        if self.accept("("):
            inner = self.parse_expr()
            self.expect(")")
            return inner
        raise SpecError(f"line {tok.line}: expected expression, got {tok.text!r}")


def parse_spec_file(text: str) -> list[FunctionSpec]:
    return Parser(tokenize(text)).parse_file()


_CONTRACT_KINDS = {
    "pre": "requires",
    "requires": "requires",
    "post": "ensures",
    "ensures": "ensures",
    "invariant": "invariant",
    "assume": "assume",
    "acquires": "acquires",
    "releases": "releases",
    "allocates": "allocates",
    "frees": "frees",
    "owns": "owns",
    "decreases": "decreases",
    "modifies": "modifies",
    "sets": "sets",
    "clears": "clears",
    "returns": "returns",
    "counts": "counts",
    "derives": "derives",
    "invalidates": "invalidates",
    "throws": "throws",
}


def parse_contract_annotations(
    annotations: list[str], name: str, params: list[tuple[str, str]]
) -> FunctionSpec | None:
    clauses: list[Clause] = []
    for text in annotations:
        head, _, rest = text.partition(":")
        kind = _CONTRACT_KINDS.get(head.strip())
        if kind is None:
            continue
        body = rest.strip()
        label = None
        result_name = None

        if kind == "ensures":
            m = re.match(r"\s*([A-Za-z_]\w*)\s*:\s*(.+)$", body)
            if m and not re.match(r"^\s*[A-Za-z_]\w*\s*:\s*:", body):
                result_name, body = m.group(1), m.group(2)
        elif kind == "invariant":
            m = re.match(r"\s*(\d+)\s*:\s*(.+)$", body)
            if m:
                label, body = m.group(1), m.group(2)

        expr = Parser(tokenize(body)).parse_expr()
        clauses.append(
            Clause(
                kind=kind,
                expr=expr,
                label=label,
                source=body.strip(),
                result_name=result_name,
                origin="source",
            )
        )

    if not clauses:
        return None
    return FunctionSpec(name=name, params=params, return_type=None, clauses=clauses)


def merge_specs(primary: FunctionSpec | None, extra: FunctionSpec | None) -> FunctionSpec | None:
    if primary is None:
        return extra
    if extra is None:
        return primary
    return FunctionSpec(
        name=primary.name,
        params=primary.params or extra.params,
        return_type=primary.return_type or extra.return_type,
        clauses=list(extra.clauses) + list(primary.clauses),
        unroll=primary.unroll if primary.unroll is not None else extra.unroll,
        line=primary.line,
    )
