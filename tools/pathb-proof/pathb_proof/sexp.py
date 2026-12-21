"""S-expression parser for Path B IR."""

from __future__ import annotations

from dataclasses import dataclass


@dataclass(frozen=True)
class Sym:
    """Sigil-prefixed quoted symbol: $"slot", @"global", &"fn"."""

    sigil: str
    name: str

    def __repr__(self) -> str:
        return f'{self.sigil}"{self.name}"'


@dataclass(frozen=True)
class Str:
    """Quoted string literal."""

    value: str

    def __repr__(self) -> str:
        return f'"{self.value}"'


class Atom(str):
    """Unquoted atom (identifier or number)."""


def _read_string(text: str, pos: int) -> tuple[str, int]:
    """Read a double-quoted string starting at `pos` (the opening quote)."""
    assert text[pos] == '"'
    pos += 1
    out: list[str] = []
    n = len(text)
    while pos < n:
        ch = text[pos]
        if ch == '"':
            return "".join(out), pos + 1
        if ch == "\\":
            pos += 1
            if pos >= n:
                raise ValueError("unterminated escape in IR string")
            esc = text[pos]
            if esc == "n":
                out.append("\n")
                pos += 1
            elif esc == "t":
                out.append("\t")
                pos += 1
            elif esc == "r":
                out.append("\r")
                pos += 1
            elif esc in ('"', "\\"):
                out.append(esc)
                pos += 1
            elif "0" <= esc <= "7" and pos + 2 < n and all("0" <= text[pos + k] <= "7" for k in (1, 2)):
                out.append(chr(int(text[pos : pos + 3], 8)))
                pos += 3
            else:
                out.append(esc)
                pos += 1
        else:
            out.append(ch)
            pos += 1
    raise ValueError("unterminated string in IR")


def parse_sexps(text: str) -> list:
    """Parse all top-level s-expressions in `text`."""
    stack: list[list] = [[]]
    i = 0
    n = len(text)
    while i < n:
        ch = text[i]
        if ch.isspace():
            i += 1
        elif ch == ";":
            nl = text.find("\n", i)
            i = n if nl == -1 else nl + 1
        elif ch == "(":
            lst: list = []
            stack[-1].append(lst)
            stack.append(lst)
            i += 1
        elif ch == ")":
            if len(stack) == 1:
                raise ValueError("unexpected ')' in IR")
            stack.pop()
            i += 1
        elif ch == '"':
            s, i = _read_string(text, i)
            stack[-1].append(Str(s))
        elif ch in ("$", "@", "&") and i + 1 < n and text[i + 1] == '"':
            s, i = _read_string(text, i + 1)
            stack[-1].append(Sym(ch, s))
        else:
            j = i
            while j < n and not text[j].isspace() and text[j] not in ("(", ")", '"'):
                j += 1
            stack[-1].append(Atom(text[i:j]))
            i = j
    if len(stack) != 1:
        raise ValueError("unclosed '(' in IR")
    return stack[0]
