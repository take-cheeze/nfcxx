"""The text of ffmpeg's filter graphs: expressions, options, links and colours, as libavfilter 6.1.1 reads them.

scripts/vision_ffmpeg.py and scripts/vision_ffmpeg_filters.py say what the filters do.
"""
import math
import re

# --- Expressions, as libavutil/eval.c reads them.


def _div(a, b):
    return a / b if b else a * math.inf


def _round(a):
    if not math.isfinite(a) or abs(a) >= 2 ** 52:
        return a
    n = math.floor(abs(a))
    return math.copysign(n + (abs(a) - n >= 0.5), a)


def _whole(f):
    return lambda a: float(f(a)) if math.isfinite(a) else a


def _clip(a, lo, hi):
    return math.nan if math.isnan(lo) or math.isnan(hi) or lo > hi else min(max(a, lo), hi)


FUNCS = {
    "sin": (1, math.sin), "cos": (1, math.cos), "tan": (1, math.tan), "exp": (1, math.exp), "log": (1, math.log),
    "atan": (1, math.atan), "asin": (1, math.asin), "acos": (1, math.acos), "sinh": (1, math.sinh), "cosh": (1, math.cosh),
    "tanh": (1, math.tanh), "abs": (1, abs), "sqrt": (1, math.sqrt), "pow": (2, math.pow), "hypot": (2, math.hypot),
    "floor": (1, _whole(math.floor)), "ceil": (1, _whole(math.ceil)), "trunc": (1, _whole(math.trunc)), "round": (1, _round),
    "mod": (2, lambda a, b: a - math.floor(_div(a, b)) * b), "min": (2, lambda a, b: a if a < b else b),
    "max": (2, lambda a, b: a if a > b else b), "eq": (2, lambda a, b: float(a == b)), "gt": (2, lambda a, b: float(a > b)),
    "gte": (2, lambda a, b: float(a >= b)), "lt": (2, lambda a, b: float(a < b)), "lte": (2, lambda a, b: float(a <= b)),
    "not": (1, lambda a: float(a == 0)), "between": (3, lambda a, lo, hi: float(lo <= a <= hi)), "clip": (3, _clip),
    "sgn": (1, lambda a: float((a > 0) - (a < 0))), "lerp": (3, lambda a, b, t: a + (b - a) * t),
    "squish": (1, lambda a: 1 / (1 + math.exp(4 * a))), "gauss": (1, lambda a: math.exp(-a * a / 2) / math.sqrt(2 * math.pi)), "atan2": (2, math.atan2),
    "bitand": (2, lambda a, b: float(int(a) & int(b))), "bitor": (2, lambda a, b: float(int(a) | int(b))),
}


_SIGNS = {"add": lambda a, b: a + b, "mul": lambda a, b: a * b, "div": _div, "neg": lambda a: -a, "pow": math.pow}


class Expression:
    """Text -> a function of the variables. `names` are the variables, `funcs` functions f(variables, x) that see them, or of
    `takes` numbers. do: what works out a function's or a sign's value in place of Python: do(name, values). signs: a minus before lerp and the like counts."""

    def __init__(self, text, names=(), funcs=None, takes=1, do=None, signs=False):
        self.text, self.names, self.funcs, self.takes, self.do = text, sorted(names, key=len, reverse=True), funcs or {}, takes, do
        self.signs = signs
        self.sign = do or (lambda name, *v: _SIGNS[name](*v))
        self.s, self.used = re.sub(r"\s", "", text), set()
        self.f = self._sum()
        if self.s:
            self._bad()

    def __call__(self, env):
        try:
            return float(self.f(env))
        except (ValueError, OverflowError):  # C has a NaN or an infinity there
            raise ValueError(f"the expression '{self.text}' has no value ffmpeg's would be sure to equal") from None

    def _bad(self):
        raise ValueError(f"the expression '{self.text}' is not understood at '{self.s}'")

    def _take(self, c):
        if self.s.startswith(c):
            self.s = self.s[len(c):]
            return True
        return False

    def _sum(self):
        f = self._term()
        while self.s[:1] in ("+", "-"):  # the sign belongs to the next term
            a, b = f, self._term()
            f = lambda e, a=a, b=b: self.sign("add", a(e), b(e))  # noqa: E731
        return f

    def _term(self):
        f = self._factor()
        while self.s[:1] in ("*", "/"):
            op = self.s[0]
            self.s = self.s[1:]
            a, b = f, self._factor()
            f = lambda e, a=a, b=b, op={"*": "mul", "/": "div"}[op]: self.sign(op, a(e), b(e))  # noqa: E731
        return f

    def _signed(self):
        sign = 1
        if self.s[:1] in ("+", "-"):
            sign = 1 if self.s[0] == "+" else -1
            self.s = self.s[1:]
        return sign, self._primary()

    def _factor(self):  # the sign is applied last: -2^2 is -4; and 2^3^2 is 8^2
        sign, f = self._signed()
        while self._take("^"):
            s, b = self._signed()
            f = lambda e, a=f, b=self._negative(b) if s < 0 else b: self.sign("pow", a(e), b(e))  # noqa: E731
        return self._negative(f) if sign < 0 else f

    def _negative(self, f):  # ffmpeg 6.1 forgets the sign before these functions
        return f if getattr(f, "bare", False) and not self.signs else (lambda e: self.sign("neg", f(e)))

    def _args(self):
        out = [self._sum()]
        while self._take(","):
            out.append(self._sum())
        if not self._take(")"):
            self._bad()
        return out

    def _primary(self):
        m = re.match(r"0[xX][0-9a-fA-F]+(?![A-Za-z_0-9.])", self.s)
        if m:
            self.s = self.s[m.end():]
            v = float(int(m[0], 16))
            return lambda env: v
        m = re.match(r"(\d+\.?\d*|\.\d+)([eE][-+]?\d+)?(?![A-Za-z_0-9.])", self.s)
        if m:
            self.s = self.s[m.end():]
            return lambda e, v=float(m[0]): v
        if self._take("("):
            f = self._sum()
            if not self._take(")"):
                self._bad()
            return f
        m = re.match(r"[A-Za-z_]\w*", self.s)
        if not m:
            self._bad()
        name = m[0]
        self.s = self.s[m.end():]
        if name in self.names:
            self.used.add(name)
            return lambda e: e[name]
        if name in ("PI", "E", "PHI"):
            return lambda e, v={"PI": math.pi, "E": math.e, "PHI": (1 + 5 ** 0.5) / 2}[name]: v
        if self._take("("):
            a = self._args()
            if name in ("if", "ifnot") and len(a) in (2, 3):
                other = a[2] if len(a) == 3 else (lambda e: 0.0)
                if self.do:
                    return lambda e: self.do(name, a[0](e), a[1](e), other(e))
                return lambda e, want=name == "if": a[1](e) if (a[0](e) != 0) == want else other(e)
            if name in FUNCS and len(a) == FUNCS[name][0]:
                f = lambda e: self.do(name, *(x(e) for x in a)) if self.do else FUNCS[name][1](*(x(e) for x in a))  # noqa: E731
                f.bare = name in ("lerp", "squish", "gauss")
                return f
            if name in self.funcs and len(a) == self.takes:
                self.used.add(name)
                return lambda e: self.funcs[name](e, *(x(e) for x in a))
        self.s = name + self.s
        self._bad()


def number(text):
    return Expression(text)({})


# --- The filter graph's text.

def _token(s, ends):
    """av_get_token: (text without quotes and backslashes, the rest from the first of `ends`)."""
    s, out, keep, i = s.lstrip(" \n\t\r"), [], 0, 0
    while i < len(s) and s[i] not in ends:
        if s[i] == "\\" and i + 1 < len(s):
            out.append(s[i + 1])
            i, keep = i + 2, len(out)
        elif s[i] == "'":
            end = s.find("'", i + 1)
            end = len(s) if end < 0 else end
            out += s[i + 1:end]
            i, keep = end + 1, len(out)
        else:
            out.append(s[i])
            i += 1
    text = "".join(out)
    return text[:keep] + text[keep:].rstrip(" \n\t\r"), s[i:]


def _labels(s):
    out = []
    s = s.lstrip()
    while s.startswith("["):
        if "]" not in s:
            raise ValueError("a label without ]")
        name, s = s[1:].split("]", 1)
        out.append(name)
        s = s.lstrip()
    return out, s


def parse_graph(text):
    """The filters of a graph as [(name, arguments, labels before, labels behind)] for each chain."""
    chains, s = [], text
    while s.strip():
        filters = []
        while True:
            into, s = _labels(s)
            m = re.match(r"\s*([\w]+)(@\w+)?\s*", s)
            if not m:
                raise ValueError(f"no filter at '{s[:40]}'")
            s, args = s[m.end():], ""
            if s.startswith("="):
                args, s = _token(s[1:], "[],;")
            out, s = _labels(s)
            filters.append((m[1], args, into, out))
            if s.startswith(","):
                s = s[1:]
                continue
            if s and not s.startswith(";"):
                raise ValueError(f"the graph '{text}' is not understood at '{s[:40]}'")
            s = s[1:]
            break
        chains.append(filters)
    return chains


def link(text, pads):
    """The filters of a graph in an order in which they can run: [(name, arguments, inputs, outputs)], and the name of the
    result. The names are of the links; None is the video of the first input, "#1" that of the second, and so on.
    pads: (name, arguments) -> (number of inputs, of outputs)."""
    steps, count = [], 0
    for chain in parse_graph(text):
        free = None  # what the filter before left without labels
        for name, args, into, out in chain:
            n, m = pads(name, args)
            if free is None:
                free = [None] * (n - len(into))
            elif len(free) > n:
                raise ValueError(f"{name}: {len(free)} inputs")
            ins, outs = into + free, list(out)
            while len(outs) < m:
                count += 1
                outs.append(count)
            if len(ins) != n or len(outs) != m:
                raise ValueError(f"{name}={args} has {n} inputs and {m} outputs")
            free = outs[len(out):]
            steps.append([name, args, ins, outs])
    made = [o for s in steps for o in s[3]]
    outside = [(s[2], j) for s in steps for j, i in enumerate(s[2]) if i not in made]
    if len(outside) > 1 and any(ins[j] is None for ins, j in outside):
        # without any label they are the videos of the inputs, one after the other, as ffmpeg hands them out
        if not all(ins[j] is None for ins, j in outside) or len(outside) > 3:
            raise ValueError(f"the graph '{text}' has an input without a label")
        for k, (ins, j) in enumerate(outside[1:], 1):
            ins[j] = f"{k}:v"
    for s in steps:
        s[2] = [i if i in made else _video(i) for i in s[2]]
    read = [i for s in steps for i in s[2] if i is not None and not str(i).startswith("#")]
    ends = [o for o in made if o not in read]
    if len(set(made)) != len(made) or len(set(read)) != len(read) or set(read) - set(made) or len(ends) != 1:
        raise ValueError(f"the graph '{text}' does not go from the video to one result")
    sources = {i for s in steps for i in s[2] if i is None or str(i).startswith("#")}
    if None not in sources and (sources or all(s[2] for s in steps)):
        raise ValueError(f"the graph '{text}' does not read the first video")
    done, order = set(sources), []
    while steps:
        ready = next((s for s in steps if done.issuperset(s[2])), None)
        if ready is None:
            raise ValueError(f"the graph '{text}' has a loop")
        steps.remove(ready)
        done.update(ready[3])
        order.append(tuple(ready))
    return order, ends[0]


def _video(label):
    """The name of a link that nothing in the graph makes: a video of an input file, else the label as it is."""
    if label is None or re.fullmatch(r"in|0(:v(:0)?)?", label):
        return None
    m = re.fullmatch(r"([1-3])(:v(:0)?)?", label)
    return f"#{m[1]}" if m else label


def options(name, args, order, constants=None):
    """The options a filter is given, by position in `order` or by name."""
    out, named, at = {}, False, 0
    alias = {k: k.split("/")[0] for k in order}
    names = {n: v for k, v in alias.items() for n in k.split("/")}
    while args:
        m = re.match(r"\s*(\w+)\s*=", args)
        if m:
            named, key, args = True, m[1], args[m.end():]
        else:
            if named or at >= len(order):
                raise ValueError(f"{name}: more options than it has at '{args}'")
            key, at = alias[order[at]], at + 1
        value, args = _token(args, ":")
        args = args[1:]
        if key not in names:
            raise ValueError(f"{name}: the option {key} is not supported")
        out[names[key]] = (constants or {}).get(value, value)
    return out

# --- Colours

_COLOURS = """
aliceblue f0f8ff antiquewhite faebd7 aqua 00ffff aquamarine 7fffd4 azure f0ffff beige f5f5dc bisque ffe4c4 black 000000 blanchedalmond
ffebcd blue 0000ff blueviolet 8a2be2 brown a52a2a burlywood deb887 cadetblue 5f9ea0 chartreuse 7fff00 chocolate d2691e coral ff7f50
cornflowerblue 6495ed cornsilk fff8dc crimson dc143c cyan 00ffff darkblue 00008b darkcyan 008b8b darkgoldenrod b8860b darkgray a9a9a9
darkgreen 006400 darkkhaki bdb76b darkmagenta 8b008b darkolivegreen 556b2f darkorange ff8c00 darkorchid 9932cc darkred 8b0000 darksalmon
e9967a darkseagreen 8fbc8f darkslateblue 483d8b darkslategray 2f4f4f darkturquoise 00ced1 darkviolet 9400d3 deeppink ff1493 deepskyblue
00bfff dimgray 696969 dodgerblue 1e90ff firebrick b22222 floralwhite fffaf0 forestgreen 228b22 fuchsia ff00ff gainsboro dcdcdc ghostwhite
f8f8ff gold ffd700 goldenrod daa520 gray 808080 green 008000 greenyellow adff2f honeydew f0fff0 hotpink ff69b4 indianred cd5c5c indigo
4b0082 ivory fffff0 khaki f0e68c lavender e6e6fa lavenderblush fff0f5 lawngreen 7cfc00 lemonchiffon fffacd lightblue add8e6 lightcoral
f08080 lightcyan e0ffff lightgoldenrodyellow fafad2 lightgreen 90ee90 lightgrey d3d3d3 lightpink ffb6c1 lightsalmon ffa07a lightseagreen
20b2aa lightskyblue 87cefa lightslategray 778899 lightsteelblue b0c4de lightyellow ffffe0 lime 00ff00 limegreen 32cd32 linen faf0e6 magenta
ff00ff maroon 800000 mediumaquamarine 66cdaa mediumblue 0000cd mediumorchid ba55d3 mediumpurple 9370d8 mediumseagreen 3cb371 mediumslateblue
7b68ee mediumspringgreen 00fa9a mediumturquoise 48d1cc mediumvioletred c71585 midnightblue 191970 mintcream f5fffa mistyrose ffe4e1 moccasin
ffe4b5 navajowhite ffdead navy 000080 oldlace fdf5e6 olive 808000 olivedrab 6b8e23 orange ffa500 orangered ff4500 orchid da70d6
palegoldenrod eee8aa palegreen 98fb98 paleturquoise afeeee palevioletred d87093 papayawhip ffefd5 peachpuff ffdab9 peru cd853f pink ffc0cb
plum dda0dd powderblue b0e0e6 purple 800080 red ff0000 rosybrown bc8f8f royalblue 4169e1 saddlebrown 8b4513 salmon fa8072 sandybrown f4a460
seagreen 2e8b57 seashell fff5ee sienna a0522d silver c0c0c0 skyblue 87ceeb slateblue 6a5acd slategray 708090 snow fffafa springgreen 00ff7f
steelblue 4682b4 tan d2b48c teal 008080 thistle d8bfd8 tomato ff6347 turquoise 40e0d0 violet ee82ee wheat f5deb3 white ffffff whitesmoke
f5f5f5 yellow ffff00 yellowgreen 9acd32
""".split()
COLOURS = {name: int(rgb, 16) for name, rgb in zip(_COLOURS[::2], _COLOURS[1::2])}


def colour(text):
    """av_parse_color: a colour's name, or #RRGGBB[AA] or 0x..., and @alpha -> (r, g, b, a)."""
    name, _, alpha = text.partition("@")
    m = re.fullmatch(r"(?:#|0[xX])?([0-9a-fA-F]{6})([0-9a-fA-F]{2})?", name)
    if name.lower() in COLOURS:
        rgb, a = COLOURS[name.lower()], 255
    elif m:
        rgb, a = int(m[1], 16), int(m[2] or "ff", 16)
    else:
        raise ValueError(f"the colour {text}")
    if alpha:
        if re.fullmatch(r"0[xX][0-9a-fA-F]+", alpha):
            a = int(alpha, 16)
        elif re.fullmatch(r"\d*\.?\d*", alpha) and alpha != ".":
            a = int(255 * float(alpha))
        else:
            raise ValueError(f"the colour {text}")
        if a > 255:
            raise ValueError(f"the colour {text}")
    return rgb >> 16, rgb >> 8 & 255, rgb & 255, a


def switch(text):
    """A boolean option."""
    if text.lower() in ("1", "true", "yes", "on", "y", "enable", "enabled"):
        return True
    if text.lower() in ("0", "false", "no", "off", "n", "disable", "disabled"):
        return False
    raise ValueError(f"{text} is not true or false")
