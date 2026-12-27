"""ffmpeg's `geq`: an expression for each pixel, which may read the frame anywhere, as nodes of doubles (scripts/vision_ints.py).

What the expression makes of the place alone is worked out here, and what it makes of one pixel, for each of the 256 values; only
the rest is arithmetic in the model. It is made of operations that round as in C, so a sine of a mean of pixels is refused.
All from the source of libavfilter and libavutil 6.1.1; nothing is proved: tests/lean-pathb/vision/front.py compares it with ffmpeg.
"""
import math

import numpy as np

from vision_ffmpeg_text import Expression
from vision_filters_key import libm

f64 = np.float64


def _map(name, n=1):
    """A function of the C library on arrays."""
    f = libm(name, n)

    def of(*a):
        a = np.broadcast_arrays(*a)
        if n == 1:
            values, at = np.unique(a[0], return_inverse=True)
            return np.fromiter(map(f, values.tolist()), f64, values.size)[at].reshape(a[0].shape)
        return np.fromiter(map(f, *(v.ravel().tolist() for v in a)), f64, a[0].size).reshape(a[0].shape)
    return of


def _bits(f):
    return lambda a, b: f(a.astype(np.int64), b.astype(np.int64)).astype(f64)


def _round(a):
    n = np.floor(abs(a))
    return np.copysign(n + (abs(a) - n >= .5), a)


def _choose(c, a, b):
    return np.where(c != 0, a, b)


# On numbers that are known
KNOWN = {
    "add": np.add, "mul": np.multiply, "neg": np.negative, "div": lambda a, b: np.where(b != 0, a / b, a * math.inf),
    "abs": np.abs, "sqrt": np.sqrt, "floor": np.floor, "ceil": np.ceil, "trunc": np.trunc, "round": _round,
    "mod": lambda a, b: a - np.floor(np.where(b != 0, a / b, a * math.inf)) * b, "min": lambda a, b: np.where(a < b, a, b), "max": lambda a, b: np.where(a > b, a, b),
    "eq": np.equal, "gt": np.greater, "gte": np.greater_equal, "lt": np.less, "lte": np.less_equal, "not": lambda a: a == 0,
    "between": lambda a, lo, hi: (a >= lo) & (a <= hi), "clip": lambda a, lo, hi: np.where(a < lo, lo, np.where(a > hi, hi, a)) + np.where(lo > hi, np.nan, 0) * 1,
    "if": _choose, "ifnot": lambda c, a, b: _choose(c, b, a), "sgn": np.sign, "lerp": lambda a, b, t: a + (b - a) * t,
    "squish": lambda a: 1 / (1 + _map("exp")(4 * a)), "gauss": lambda a: _map("exp")(-a * a / 2) / math.sqrt(2 * math.pi),
    "bitand": _bits(np.bitwise_and), "bitor": _bits(np.bitwise_or),
    **{n: _map(n) for n in ("sin", "cos", "tan", "exp", "log", "atan", "asin", "acos", "sinh", "cosh", "tanh")},
    **{n: _map(n, 2) for n in ("pow", "hypot", "atan2")},
}


class Place:
    """A number for each pixel that is known: an array of [1 or H, 1 or W]. args: what it was made of, by op."""

    def __init__(self, array, op=None, args=()):
        self.array, self.op, self.args = array, op, args


class Byte:
    """A number for each value of one pixel, an image."""

    def __init__(self, image, table):
        self.image, self.table = image, table


class _Geq:
    def __init__(self, g, planes, a):
        self.g, self.planes, self.nearest, self.whole_frame = g, planes, a["nearest"], a["last"]
        self.h, self.w = planes[a["plane"]].size
        names = ("g", "b", "r", "alpha") if a["rgb"] else ("lum", "cb", "cr", "alpha")
        funcs = {n: self._reader(i) for i, n in enumerate(names)} | {"p": self._reader(a["plane"])}
        self.reals = {}
        env = {"X": np.arange(self.w)[None], "Y": np.arange(self.h)[:, None], "W": self.w, "H": self.h, "SW": float(a["scale"][0]), "SH": float(a["scale"][1])}
        env = {k: Place(np.array(v, f64).reshape((1, 1) if np.ndim(v) == 0 else np.shape(v))) for k, v in env.items()}
        self.value = self._made(Expression(a["expr"], env, funcs, takes=2, do=self.do, signs=a["signs"]).f(env))

    def _made(self, v):
        return Place(np.full((1, 1), v, f64)) if isinstance(v, float) else v

    def do(self, op, *args):
        args = [self._made(v) for v in args]
        with np.errstate(all="ignore"):
            if all(isinstance(v, Place) for v in args):
                got = np.asarray(KNOWN[op](*(v.array for v in args)), f64)
                return Place(got, op, args if min(got.shape) > 1 else ())
            pixels = {v.image.u8 for v in args if isinstance(v, Byte)}
            if len(pixels) == 1 and all(isinstance(v, Byte) or isinstance(v, Place) and v.array.size == 1 for v in args):
                got = KNOWN[op](*(v.table if isinstance(v, Byte) else v.array[0] for v in args))
                return Byte(next(v.image for v in args if isinstance(v, Byte)), np.broadcast_to(np.asarray(got, f64), 256))
        f = getattr(self, "on_" + op, None)
        if f is None:
            raise ValueError(f"geq: {op}(...) of more than one pixel, or of a pixel and its place")
        if op in ("if", "ifnot") and isinstance(args[0], Place) and args[0].array.size == 1:
            return args[1 if (args[0].array[0, 0] != 0) == (op == "if") else 2]
        return f(*map(self.real, args))

    def real(self, v):
        """The value as a Real, or as a number if it is one everywhere."""
        if not isinstance(v, (Place, Byte)):
            return v
        if id(v) not in self.reals:
            self.reals[id(v)] = v, self._real(v)
        return self.reals[id(v)][1]

    def _real(self, v):
        g, known = self.g, v.array if isinstance(v, Place) else v.table
        if not np.isfinite(known).all():
            raise ValueError("geq: a division by 0, or another value that is not a number")
        if isinstance(v, Byte):
            return g.real_table(v.table, v.image, f64)
        if known.size == 1:
            return float(known[0, 0])
        if known.shape[1] == 1:
            return g.real_rows(known[:, 0], self.w)
        if known.shape[0] == 1:
            return g.real_cols(known[0], self.h)
        if (known == np.floor(known)).all() and known.max() - known.min() < 256:
            return g.real(g.plane(known.astype(int)), f64)
        f = getattr(self, "on_" + str(v.op), None)
        if f and v.op != "mod":
            args = [self.real(x) for x in v.args]
            if any(not isinstance(x, float) for x in args):
                try:
                    return f(*args)
                except ArithmeticError:
                    pass
        return g.real_plane(known)

    def whole(self, v):
        """The value, a whole number that is not negative, as an image."""
        g = self.g
        if isinstance(v, Place):
            return g.plane(np.broadcast_to(v.array, (self.h, self.w)).astype(int))
        return g.table(v.table.astype(int).tolist(), v.image) if isinstance(v, Byte) else v.int()

    # --- on Reals and numbers

    def on_add(self, a, b):
        return a + b

    def on_mul(self, a, b):
        return a * b

    def on_neg(self, a):
        return a * -1.0

    def on_div(self, a, b):
        return a / b if isinstance(a, self._kind) else self._const(a, b) / b

    @property
    def _kind(self):
        from vision_ints import Real
        return Real

    def _const(self, v, like):
        return v if isinstance(v, self._kind) else like * 0.0 + v

    def on_abs(self, a):
        return a.max(a * -1.0)

    def on_sqrt(self, a):
        if a.lo < 0:
            raise ValueError("geq: the root of what may be negative")
        return a.sqrt()

    def on_floor(self, a):
        return a.floor()

    def on_ceil(self, a):
        return (a * -1.0).floor() * -1.0

    def on_trunc(self, a):
        return a.floor() if a.lo >= 0 else self.g.real_above(a, 0, a.floor(), self.on_ceil(a))

    def on_round(self, a):
        n = self.on_abs(a)
        f = n.floor()
        n = f + self.g.real_above(.5, n - f, 0.0 * f, 1.0)
        return n if a.lo >= 0 else self.g.real_above(a, 0, n, n * -1.0)

    def on_mod(self, a, b):
        return self._const(a, b) - (self.on_div(a, b)).floor() * b

    def on_min(self, a, b):
        return a.min(b) if isinstance(a, self._kind) else b.min(a)

    def on_max(self, a, b):
        return a.max(b) if isinstance(a, self._kind) else b.max(a)

    def _bit(self, a, b, yes=1, no=0):
        """yes if a > b, a number."""
        return self.g.real(self.g.above(a, b, yes, no), f64)

    def on_gt(self, a, b):
        return self._bit(a, b)

    def on_lt(self, a, b):
        return self._bit(b, a)

    def on_gte(self, a, b):
        return self._bit(b, a, 0, 1)

    def on_lte(self, a, b):
        return self._bit(a, b, 0, 1)

    def on_eq(self, a, b):
        return self.on_gte(a, b) * self.on_lte(a, b)

    def on_not(self, a):
        return self.on_eq(a, 0.0)

    def on_sgn(self, a):
        return self.on_gt(a, 0.0) - self.on_lt(a, 0.0)

    def on_between(self, a, lo, hi):
        both = [self.on_gte(a, lo) if self._any(a, lo) else float(a >= lo), self.on_lte(a, hi) if self._any(a, hi) else float(a <= hi)]
        return both[0] * both[1]

    def _any(self, *v):
        return any(isinstance(x, self._kind) for x in v)

    def on_clip(self, a, lo, hi):
        ends = [(v.lo, v.hi) if isinstance(v, self._kind) else (v, v) for v in (lo, hi)]
        if ends[0][1] > ends[1][0]:
            raise ValueError("geq: clip between a least value that may be above the most")
        a = self.on_max(a, lo) if self._any(a, lo) else max(a, lo)
        return self.on_min(a, hi)

    def on_lerp(self, a, b, t):
        return (b - a if self._any(b) or not self._any(a) else self._const(b, a) - a) * t + a

    def on_if(self, c, a, b):
        c = self.on_abs(c)
        if not self._any(a, b):
            return self.g.real_above(c, 0, 0.0 * c + a, b)
        return self.g.real_above(c, 0, a, b)

    def on_ifnot(self, c, a, b):
        return self.on_if(c, b, a)

    # --- the frame

    def _reader(self, plane):
        return lambda env, x, y: self._pixel(plane, self._made(x), self._made(y))

    def _pixel(self, plane, x, y):
        if plane >= len(self.planes):
            return Place(np.zeros((1, 1)))
        v, places = self.planes[plane], []
        for p, n in ((x, v.w), (y, v.h)):
            n -= 1 if self.nearest or self.whole_frame else 2  # 6.1.1 never takes the last column and row alone
            if n < 0:
                raise ValueError(f"geq: a plane of {v.w}x{v.h}")
            if not isinstance(p, self._kind) and np.isnan(p.array if isinstance(p, Place) else p.table).any():
                raise ValueError("geq: a place that is not a number")
            p = self.do("clip", p, 0.0, float(n))
            at = self.do("trunc", p)
            part = Place(np.zeros((1, 1))) if self.nearest else self.do("add", p, self.do("neg", at))
            if isinstance(part, (Place, Byte)) and not (part.array if isinstance(part, Place) else part.table).any():
                part = None
            places.append((at, part))
        (x, dx), (y, dy) = places

        def behind(p, n):
            p = self.do("add", p, 1.0)
            return self.do("min", p, n - 1.0) if self.whole_frame else p

        def read(i, j):
            return self._read(v, behind(y, v.h) if i else y, behind(x, v.w) if j else x)

        def between(d, a, b):
            return self.do("add", self.do("mul", self.do("add", 1.0, self.do("neg", d)), a), self.do("mul", d, b))
        if self.nearest or not dx and not dy:
            return read(0, 0)
        zero = Place(np.zeros((1, 1)))
        return between(dy or zero, *(between(dx or zero, read(i, 0), read(i, 1)) for i in (0, 1)))

    def _read(self, v, y, x):
        g = self.g
        if isinstance(x, Place) and isinstance(y, Place):
            xs, ys = x.array.astype(int), y.array.astype(int)
            if xs.shape[0] == 1 and ys.shape[1] == 1:
                got = g.pick(g.pick(v, 2, np.broadcast_to(ys[:, 0], self.h)), 3, np.broadcast_to(xs[0], self.w))
            else:
                got = g.taken(v, g.plane(np.broadcast_to(ys * v.w + xs, (self.h, self.w))))
        else:
            got = g.at(v, self.whole(y), self.whole(x))
        return Byte(got, np.arange(256).astype(f64))

    def byte(self):
        """(uint8_t) of a double, as a processor of the x86 family does it: the lower bits of 32, and of any other number 0."""
        g, v = self.g, self.value

        def known(a):
            with np.errstate(invalid="ignore"):
                fits = abs(np.trunc(a)) < 2 ** 31
            return np.where(fits, np.trunc(np.where(fits, a, 0)).astype(np.int64) & 255, 0)
        if isinstance(v, Place):
            return g.plane(np.broadcast_to(known(v.array), (self.h, self.w)))
        if isinstance(v, Byte):
            return g.table(known(v.table).tolist(), v.image)
        if max(-v.lo, v.hi) >= 2 ** 31:
            raise ValueError("geq: a value that may be too large for an int")
        v = v.int()
        return v if 0 <= v.lo and v.hi <= 255 else g.clamp(g.sub(v, g.mul(g.shr(v, 8), 256)))


def _geq(g, planes, a):
    try:
        v = _Geq(g, planes, a).byte()
    except ZeroDivisionError as e:
        raise ValueError(f"geq: {e}") from None
    return [g.add(v, 0)]


WRITTEN = {"geq": (("expr", "plane", "rgb", "nearest", "scale", "last", "signs"), _geq)}
