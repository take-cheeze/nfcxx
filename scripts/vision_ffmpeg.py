#!/usr/bin/env python3
"""The filters of an ffmpeg command as an ONNX model.

    vision_ffmpeg.py -o OUT.onnx 'ffmpeg -s 1920x1080 -pix_fmt yuv420p -f rawvideo -i in.yuv -vf "hflip,crop=960:540" out.yuv'
    vision_ffmpeg.py -o OUT.onnx --size 1920x1080 'ffmpeg -i in.mp4 -vf "format=gray,lut=val*0.8,dilation" out.mp4'
        --custom        nodes of the domain nfcxx.ffmpeg, with their definitions; else ai.onnx operators only
        --like FFMPEG   the edges and the rdiv of `convolution` as this program has them (default: the source of 6.1.1)

The model has an input and an output of [1, 1, H, W] for each plane: x and y for gray, else x0, x1, x2 and y0, y1, y2 in
ffmpeg's order (Y U V; G B R). It takes the frames as the filters get them: decoded, and converted by a `format` that the
filters begin with. What would make other pixels than the model is refused, by name: filters and options that are not
known here, a conversion, a scaling, an expression that depends on time.
"""
import argparse
import math
import re
import shlex
import subprocess
import sys

import numpy as np
from onnx import helper

import vision_onnx

# name: (the planes' log2 shrink of width and height, component of each plane in `lut`, limited range)
FORMATS = {"gray": ([(0, 0)], "c", False), "gbrp": ([(0, 0)] * 3, "gbr", False),
           "yuv420p": ([(0, 0), (1, 1), (1, 1)], "yuv", True), "yuv422p": ([(0, 0), (1, 0), (1, 0)], "yuv", True),
           "yuv444p": ([(0, 0)] * 3, "yuv", True), "yuv440p": ([(0, 0), (0, 1), (0, 1)], "yuv", True)}
FORMATS["gray8"] = FORMATS["gray"]
ALIAS = {"gray8": "gray"}

# --- Expressions, as libavutil/eval.c reads them.


def _div(a, b):
    return a / b if b else a * math.inf


def _round(a):
    return math.copysign(math.floor(abs(a) + 0.5), a) if math.isfinite(a) and abs(a) < 2 ** 52 else a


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
    "bitand": (2, lambda a, b: float(int(a) & int(b))), "bitor": (2, lambda a, b: float(int(a) | int(b))),
}


class Expression:
    """Text -> a function of the variables. `names` are the variables, `funcs` one-argument functions that see them."""

    def __init__(self, text, names=(), funcs=None):
        self.text, self.names, self.funcs = text, sorted(names, key=len, reverse=True), funcs or {}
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
            f = lambda e, a=a, b=b: a(e) + b(e)  # noqa: E731
        return f

    def _term(self):
        f = self._factor()
        while self.s[:1] in ("*", "/"):
            op = self.s[0]
            self.s = self.s[1:]
            a, b = f, self._factor()
            f = (lambda e, a=a, b=b: a(e) * b(e)) if op == "*" else (lambda e, a=a, b=b: _div(a(e), b(e)))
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
            f = lambda e, a=f, b=b, s=s: math.pow(a(e), s * b(e))  # noqa: E731
        return f if sign == 1 else (lambda e, f=f: -f(e))

    def _args(self):
        out = [self._sum()]
        while self._take(","):
            out.append(self._sum())
        if not self._take(")"):
            self._bad()
        return out

    def _primary(self):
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
                return lambda e, want=name == "if": a[1](e) if (a[0](e) != 0) == want else other(e)
            if name in FUNCS and len(a) == FUNCS[name][0]:
                return lambda e: FUNCS[name][1](*(x(e) for x in a))
            if name in self.funcs and len(a) == 1:
                self.used.add(name)
                return lambda e: self.funcs[name](e, a[0](e))
        self.s = name + self.s
        self._bad()


def _number(text):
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
    """The filters [(name, arguments)] of a graph that is one chain, which may be written in parts joined by labels."""
    chains, s = [], text
    while s.strip():
        filters, first, last = [], None, None
        while True:
            into, s = _labels(s)
            if filters and into:
                raise ValueError(f"the graph '{text}' is not one chain")
            first = into if first is None else first
            m = re.match(r"\s*([\w]+)(@\w+)?\s*", s)
            if not m:
                raise ValueError(f"no filter at '{s[:40]}'")
            s, args = s[m.end():], ""
            if s.startswith("="):
                args, s = _token(s[1:], "[],;")
            filters.append((m[1], args))
            last, s = _labels(s)
            if s.startswith(",") and not last:
                s = s[1:]
                continue
            if s and not s.startswith(";"):
                raise ValueError(f"the graph '{text}' is not one chain")
            s = s[1:]
            break
        if len(first) > 1 or len(last) > 1:
            raise ValueError("a filter with more than one input or output")
        chains.append((first[0] if first else None, filters, last[0] if last else None))
    at = [c for c in chains if c[0] is None or re.fullmatch(r"in|0(:v(:0)?)?", c[0])]
    if len(at) != 1:
        raise ValueError(f"the graph '{text}' is not one chain from the video")
    out, c = [], at[0]
    while True:
        chains.remove(c)
        out += c[1]
        after = [d for d in chains if d[0] is not None and d[0] == c[2]]
        if not after:
            break
        c = after[0]
    if chains:
        raise ValueError(f"the graph '{text}' is not one chain")
    return out


def _options(name, args, order, constants=None):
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


# --- The filters. Each one adds to the planes' lists of vision_onnx filters.

class Frame:
    def __init__(self, fmt, w, h):
        self.fmt, self.w, self.h = ALIAS.get(fmt, fmt), w, h
        self.sub, self.comps, self.limited = FORMATS[fmt]
        self.lines = [[] for _ in self.sub]

    def size(self, p):
        sw, sh = self.sub[p]
        return -(-self.h >> sh), -(-self.w >> sw)

    def all(self, *lines):
        for own in self.lines:
            own += lines


def _table(values):
    return "table " + " ".join(map(str, values))


def _integer(d, what):
    if not (math.isfinite(d) and abs(d) < 2 ** 31):
        raise ValueError(f"{what} is {d}")
    return d


def _negate(f, args, _):
    o = _options("negate", args, ["components", "negate_alpha"])
    rgb = f.fmt == "gbrp"
    flags = {c: i for i, c in enumerate("yuv")} | {c: "gbr".index(c) for c in "rgb"}
    if "components" in o:
        names = o["components"].split("+")
        if not all(n in flags and (n in "rgb") == rgb and flags[n] < len(f.lines) for n in names):
            raise ValueError(f"negate: the components {o['components']} of {f.fmt}")
        for p in {flags[n] for n in names}:
            f.lines[p].append("negate")
    else:
        f.all("negate")


def _lut(f, args, _):
    o = _options("lut", args, ["c0/y/r", "c1/u/g", "c2/v/b", "c3/a"])

    def level(e):
        return (e["clipval"] - e["minval"]) / (e["maxval"] - e["minval"])

    def scaled(e, v):
        return v * (e["maxval"] - e["minval"]) + e["minval"]

    def bt709(e, g):
        v = level(e)
        return scaled(e, 4.5 * v if v < 0.018 else 1.099 * math.pow(v, 1.0 / g) - 0.099)
    funcs = {"gammaval": lambda e, g: scaled(e, math.pow(level(e), g)), "gammaval709": bt709}
    for p in range(len(f.lines)):
        comp = {"g": 1, "b": 2, "r": 0}[f.comps[p]] if f.fmt == "gbrp" else p
        text = o.get(["c0", "c1", "c2"][comp], "clipval")
        e = Expression(text, ("w", "h", "val", "maxval", "minval", "negval", "clipval"), funcs)
        lo, hi = (16, 240 if p else 235) if f.limited else (0, 255)
        t = []
        for v in range(256):
            r = e({"w": f.w, "h": f.h, "val": v, "maxval": hi, "minval": lo, "negval": min(max(lo + hi - v, lo), hi),
                   "clipval": min(max(v, lo), hi)})
            t.append(min(max(int(_integer(r, f"lut: '{text}' of {v}")), 0), 255))
        if t != list(range(256)):
            f.lines[p].append(_table(t))


def _limiter(f, args, _):
    o = _options("limiter", args, ["min", "max", "planes"])
    lo, hi, planes = (int(_number(o.get(k, d))) for k, d in (("min", "0"), ("max", "65535"), ("planes", "15")))
    lo, hi = min(lo, 255), min(hi, 255)
    if lo > hi:
        raise ValueError("limiter: min is more than max")
    for p, own in enumerate(f.lines):
        if planes >> p & 1:
            own.append(_table([min(max(v, lo), hi) for v in range(256)]))


def _plain(*lines):
    def add(f, args, _):
        if args:
            raise ValueError("an option for a filter that has none")
        f.all(*lines)
    return add


def _transpose(f, args, _):
    names = {"cclock_flip": 0, "clock": 1, "cclock": 2, "clock_flip": 3}
    o = _options("transpose", args, ["dir", "passthrough"], names)
    d = int(_number(str(o.get("dir", 0))))
    if o.get("passthrough", "none") not in ("none", "0") or d not in range(4):
        raise ValueError("transpose: passthrough is not supported")
    if any(a != b for a, b in f.sub):
        raise ValueError(f"transpose would convert {f.fmt}")
    f.all("transpose", *([], ["hflip"], ["vflip"], ["hflip", "vflip"])[d])
    f.w, f.h = f.h, f.w


def _crop(f, args, _):
    o = _options("crop", args, ["w/out_w", "h/out_h", "x", "y", "keep_aspect", "exact"])
    sw, sh = max(s[0] for s in f.sub), max(s[1] for s in f.sub)
    env = dict.fromkeys(("x", "y", "out_w", "ow", "out_h", "oh", "t"), math.nan)
    env |= {"in_w": f.w, "iw": f.w, "in_h": f.h, "ih": f.h, "a": float(np.float32(f.w) / f.h), "hsub": 1 << sw, "vsub": 1 << sh, "n": 0}
    e = {k: Expression(o.get(k, d), env) for k, d in (("w", "iw"), ("h", "ih"), ("x", "(in_w-out_w)/2"), ("y", "(in_h-out_h)/2"))}
    if any(x.used & {"n", "t"} for x in e.values()) or e["w"].used & {"x", "y"} or e["h"].used & {"x", "y"}:
        raise ValueError("crop: a position that depends on time, or a size that depends on the position")

    def let(names, x):
        v = x(env)
        env.update(dict.fromkeys(names, v))
        return v

    def lrint(v, what):
        return round(_integer(v, f"crop: {what}"))
    let(("out_w", "ow"), e["w"])
    h = lrint(let(("out_h", "oh"), e["h"]), "h")
    w = lrint(let(("out_w", "ow"), e["w"]), "w")
    exact = o.get("exact", "0") in ("1", "true", "yes", "on", "enable", "enabled")
    even = (lambda v, s: v) if exact else (lambda v, s: v & ~((1 << s) - 1))
    w, h = even(w, sw), even(h, sh)
    if not (0 < w <= f.w and 0 < h <= f.h):
        raise ValueError(f"crop: {w}x{h} of {f.w}x{f.h}")
    let(("x",), e["x"])
    y = lrint(let(("y",), e["y"]), "y")
    x = lrint(let(("x",), e["x"]), "x")
    x, y = even(min(max(x, 0), f.w - w), sw), even(min(max(y, 0), f.h - h), sh)
    for own, (a, b) in zip(f.lines, f.sub):
        own.append(f"crop {y >> b} {x >> a} {-(-h >> b)} {-(-w >> a)}")
    f.w, f.h = w, h


def _convolution(f, args, like):
    o = _options("convolution", args, [f"{p}{k}" for k in ("m", "rdiv", "bias", "mode") for p in range(4)])
    border, reads_rdiv = like
    for p, own in enumerate(f.lines):
        text = o.get(f"{p}m", "0 0 0 0 1 0 0 0 0")
        if o.get(f"{p}mode", "square") not in ("square", "0"):
            raise ValueError("convolution: only square matrices")
        if not re.fullmatch(r"\s*[-+]?\d+([ |]+[-+]?\d+)*\s*", text):
            raise ValueError(f"convolution: the matrix '{text}'")
        m = [int(v) for v in re.split(r"[ |]+", text.strip())]
        if len(m) not in (9, 25, 49):
            raise ValueError(f"convolution: a matrix of {len(m)} numbers")
        rdiv = float(np.float32(_number(o.get(f"{p}rdiv", "0")))) if reads_rdiv else 0
        rdiv = rdiv or float(np.float32(1.0 / (sum(m) or 1)))
        bias = float(np.float32(_number(o.get(f"{p}bias", "0"))))
        if sum(map(abs, m)) == 1 and m[len(m) // 2] == 1 and rdiv == 1 and bias == 0:
            continue
        if rdiv <= 0:
            raise ValueError("convolution: a matrix with a negative sum")
        own.append(vision_onnx.filter_of(vision_onnx.custom_node(
            vision_onnx.FF, "convolution", "x", "y", matrix=m, rdiv=rdiv, bias=bias, border=border)))


def _neighbour(line):
    def add(f, args, _):
        o = _options(line[3:], args, ["coordinates", *(f"threshold{i}" for i in range(4))])
        if _number(o.get("coordinates", "255")) != 255:
            raise ValueError("only all 8 coordinates")
        for p, own in enumerate(f.lines):
            t = _number(o.get(f"threshold{p}", "65535"))
            if t == 0:
                continue  # ffmpeg copies the plane
            if t < 255:
                raise ValueError("a threshold")
            own.append(line)
    return add


FILTERS = {"negate": _negate, "lut": _lut, "lutyuv": _lut, "lutrgb": _lut, "limiter": _limiter, "hflip": _plain("hflip"),
           "vflip": _plain("vflip"), "transpose": _transpose, "crop": _crop, "convolution": _convolution,
           "erosion": _neighbour("ff.erosion"), "dilation": _neighbour("ff.dilation"), "null": _plain(), "copy": _plain()}


def filters(text, w=None, h=None, fmt=None, like=("ffmpeg", False)):
    """A filter graph's text -> the Frame it answers, for frames of w x h in the pixel format fmt."""
    chain, frame = parse_graph(text) if text else [], None
    for name, args in chain:
        if name in ("format", "noformat"):
            o = _options(name, args, ["pix_fmts"])
            fmts = [ALIAS.get(v, v) for v in o.get("pix_fmts", "").split("|")]
            now = frame.fmt if frame else fmt
            if name == "noformat" or (now and now not in fmts) or (not now and len(fmts) != 1):
                raise ValueError(f"{name}={args} would convert {now or 'the frames'}")
            fmt = now or fmts[0]
            continue
        if frame is None:
            frame = _frame(fmt, w, h)
        if name not in FILTERS:
            raise ValueError(f"the filter {name} is not supported (there are {', '.join(sorted(FILTERS))})")
        if name == {"yuv": "lutrgb", "rgb": "lutyuv"}["rgb" if frame.fmt == "gbrp" else "yuv"] or (name == "lutyuv" and frame.fmt == "gray"):
            raise ValueError(f"{name} would convert {frame.fmt}")
        try:
            FILTERS[name](frame, args, like)
        except ValueError as e:
            raise ValueError(f"{name}={args}: {e}" if name not in str(e) else str(e)) from None
    return frame or _frame(fmt, w, h)


def _frame(fmt, w, h):
    if fmt is None:
        raise ValueError("the pixel format of the frames is not known: begin the filters with format=..., or give -pix_fmt before -i")
    if fmt not in FORMATS:
        raise ValueError(f"the pixel format {fmt} is not supported (there are {', '.join(FORMATS)})")
    if not w:
        raise ValueError("the size of the frames is not known: give --size WxH, or -s before -i")
    return Frame(fmt, w, h)


# --- The command line.

# Options that do not change what a frame looks like, up to what the encoder does: without and with a value
SWITCHES = "y n hide_banner nostdin stats nostats an sn dn shortest re noautorotate".split()
VALUES = """v loglevel c codec c:v codec:v vcodec c:a codec:a acodec b b:v b:a crf q q:v qp preset tune profile:v level g bf threads
filter_threads filter_complex_threads f r framerate ss t to frames frames:v vframes loop stream_loop movflags map metadata
benchmark_format fps_mode vsync color_range colorspace color_primaries color_trc""".split()
SIZES = {"qcif": "176x144", "cif": "352x288", "vga": "640x480", "svga": "800x600", "xga": "1024x768", "hd480": "852x480",
         "hd720": "1280x720", "hd1080": "1920x1080", "uhd2160": "3840x2160"}


def parse_size(text):
    m = re.fullmatch(r"(\d+)x(\d+)", SIZES.get(text, text))
    if not m or not int(m[1]) or not int(m[2]):
        raise ValueError(f"the size {text}")
    return int(m[1]), int(m[2])


def parse_command(command):
    """An ffmpeg command, as text or as arguments -> {"graph", "size", "pix_fmt"} (None: it does not say)."""
    args = shlex.split(command) if isinstance(command, str) else list(command)
    if args and re.search(r"(^|/)ffmpeg[^/]*$", args[0]) and not args[0].startswith("-"):
        args = args[1:]
    got, before, inp, outs = {"graph": "", "size": None, "pix_fmt": None}, True, None, 0
    out_fmt = None
    i = 0
    while i < len(args):
        a = args[i]
        if not a.startswith("-") or a == "-":
            outs += 1
            i += 1
            continue
        name = a[1:]
        if name in SWITCHES:
            i += 1
            continue
        if i + 1 >= len(args):
            raise ValueError(f"no value for {a}")
        value = args[i + 1]
        i += 2
        if name == "i":
            if inp is not None:
                raise ValueError("more than one input")
            inp, before = value, False
        elif name in ("vf", "filter:v", "filter:v:0", "filter_complex", "lavfi"):
            if before or outs:
                raise ValueError(f"{a} is not for the output")
            if got["graph"]:
                raise ValueError("filters given twice")
            got["graph"] = value
        elif name in ("s", "video_size", "s:v"):
            if not before:
                raise ValueError(f"{a} for the output scales the frames")
            got["size"] = parse_size(value)
        elif name in ("pix_fmt", "pixel_format"):
            if before:
                got["pix_fmt"] = ALIAS.get(value, value)
            else:
                out_fmt = ALIAS.get(value, value)
        elif name not in VALUES:
            raise ValueError(f"the option {a} is not known here, and may change the frames")
    if inp is None:
        raise ValueError("no input (-i)")
    if outs != 1:
        raise ValueError(f"{outs} outputs instead of one")
    m = re.search(r"(?:^|[=:])(?:s|size)=(\w+)", inp)
    if got["size"] is None and m and "=" in inp:  # a source of lavfi
        got["size"] = parse_size(m[1])
    return got | {"out_fmt": out_fmt}


def to_model(command, size=None, custom=False, like=("ffmpeg", False)):
    """The model of a command's filters. size: (W, H), if the command does not say."""
    c = parse_command(command)
    if size and c["size"] and tuple(size) != c["size"]:
        raise ValueError(f"the command's size is {c['size'][0]}x{c['size'][1]}")
    w, h = c["size"] or size or (None, None)
    frame = filters(c["graph"], w, h, c["pix_fmt"], like)
    if c["out_fmt"] not in (None, frame.fmt):
        raise ValueError(f"-pix_fmt {c['out_fmt']} converts the filters' {frame.fmt}")
    return frame_model(frame, w, h, custom)


def frame_model(frame, w, h, custom=False):
    first, n = Frame(frame.fmt, w, h), len(frame.lines)
    nodes, ins, outs = [], [], []
    for p, lines in enumerate(frame.lines):
        x, y = ("x", "y") if n == 1 else (f"x{p}", f"y{p}")
        ins.append(vision_onnx.image(x, first.size(p)))
        outs.append(vision_onnx.image(y, frame.size(p)))
        names = [x, *(f"{y}_{i}" for i in range(1, len(lines))), y]
        for i, line in enumerate(lines):
            node = vision_onnx.node_of(line, names[i], names[i + 1])
            if node.op_type == "LUT":
                node = vision_onnx.custom_node(vision_onnx.FF, "lut", names[i], names[i + 1], table=list(node.attribute[0].ints))
            nodes.append(node)
        if not lines:
            nodes.append(helper.make_node("Identity", [x], [y]))
    graph = helper.make_graph(nodes, "ffmpeg", ins, outs)
    model = helper.make_model(graph, opset_imports=vision_onnx.imports(), ir_version=8)
    return (vision_onnx.define if custom else vision_onnx.lower)(model)


def probe(ffmpeg="ffmpeg"):
    """(border, whether rdiv is read) of `convolution` in this ffmpeg: builds of one version differ in both."""
    def run(row, matrix):
        x = np.tile(np.array(row, dtype=np.uint8), (8, 1))
        cmd = [ffmpeg, "-v", "error", "-f", "rawvideo", "-pix_fmt", "gray", "-s", f"{len(row)}x8", "-i", "-", "-vf",
               f"convolution={matrix}", "-pix_fmt", "gray", "-f", "rawvideo", "-"]
        got = subprocess.run(cmd, input=x.tobytes(), capture_output=True, check=True).stdout
        return np.frombuffer(got, np.uint8).reshape(x.shape)[4]
    edge = run(range(20), "0m='0 0 0 0 0 1 0 0 0'")[19]
    if edge not in (18, 19):
        raise ValueError(f"{ffmpeg} has unknown edges in convolution")
    return ("ffmpeg" if edge == 19 else "reflect101",
            int(run([100] * 20, "0m='0 0 0 0 1 1 0 0 0':0rdiv=0.25")[4]) == 50)


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("-o", metavar="OUT.onnx", required=True)
    ap.add_argument("--size", metavar="WxH")
    ap.add_argument("--custom", action="store_true")
    ap.add_argument("--like", metavar="FFMPEG")
    ap.add_argument("command", nargs="+", help="the command, as one argument or after --")
    a = ap.parse_args()
    try:
        like = probe(a.like) if a.like else ("ffmpeg", False)
        model = to_model(a.command[0] if len(a.command) == 1 else a.command, a.size and parse_size(a.size), a.custom, like)
    except ValueError as e:
        sys.exit("vision_ffmpeg: %s" % e)
    with open(a.o, "wb") as f:
        f.write(model.SerializeToString())


if __name__ == "__main__":
    main()
