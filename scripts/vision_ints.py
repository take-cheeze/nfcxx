"""Exact integer arithmetic on images, written as ai.onnx operators: what colour conversions and resizing are made of.

A Val is an image [1, 1, H, W] of int32 whose least and greatest value are known, so that a sum that could leave int32 and
a cast that could cut a value are errors here and not wrong pixels. scripts/vision_resize.py (OpenCV) and
scripts/vision_swscale.py (ffmpeg) write their functions with it; scripts/vision_onnx.py makes nodes and models of them.
Nothing here is proved, unlike lean/Vision: tests/lean-pathb/vision/front.py compares it with OpenCV and ffmpeg.
"""
import numpy as np
from onnx import TensorProto, helper, numpy_helper


class Val:
    def __init__(self, h, w, lo=0, hi=255, u8=None, i32=None):
        self.h, self.w, self.lo, self.hi, self.u8, self.i32 = h, w, int(lo), int(hi), u8, i32

    @property
    def size(self):
        return [self.h, self.w]


class Ints:
    def __init__(self, prefix=""):
        self.prefix, self.nodes, self.inits, self.done, self.count = prefix, [], {}, {}, 0

    # --- nodes

    def const(self, value, dtype=np.int32):
        a = np.asarray(value, dtype=dtype)
        key = (a.dtype.str, a.shape, a.tobytes())
        if key not in self.inits:
            self.inits[key] = numpy_helper.from_array(a, f"{self.prefix}c{len(self.inits)}")
        return self.inits[key].name

    def op(self, op, *ins, **attrs):
        key = (op, ins, repr(sorted(attrs.items())))  # the same again is the same value
        if key not in self.done:
            self.count += 1
            self.done[key] = f"{self.prefix}n{self.count}"
            self.nodes.append(helper.make_node(op, list(ins), [self.done[key]], **attrs))
        return self.done[key]

    def finish(self, vals, names):
        """The nodes and initializers, with these images as the uint8 values `names`."""
        made, new = {n.output[0]: n for n in self.nodes}, {}
        for v, name in zip(vals, names):
            got = self.byte(v)
            made = {n.output[0]: n for n in self.nodes}
            if got in made and got not in new:
                new[got] = name
            else:
                self.nodes.append(helper.make_node("Identity", [got], [name]))
        for n in self.nodes:
            n.input[:] = [new.get(i, i) for i in n.input]
            n.output[:] = [new.get(o, o) for o in n.output]
        return self.nodes, list(self.inits.values())

    # --- values

    def image(self, name, size):
        return Val(size[0], size[1], u8=name)

    def flat(self, h, w, value):
        """An image of one value."""
        return Val(h, w, value, value, u8=self.op("ConstantOfShape", self.const([1, 1, h, w], np.int64),
                                                  value=helper.make_tensor("v", TensorProto.UINT8, [1], [value])))

    def striped(self, values, w):
        """An image whose rows have one value each."""
        if len(set(values)) == 1:
            return self.flat(len(values), w, values[0])
        column = self.const(np.reshape(values, (1, 1, -1, 1)), np.uint8)
        return Val(len(values), w, min(values), max(values), u8=self.op("Expand", column, self.const([1, 1, len(values), w], np.int64)))

    def int(self, v):
        if v.i32 is None:
            v.i32 = self.op("Cast", v.u8, to=TensorProto.INT32)
        return v.i32

    def byte(self, v):
        if v.u8 is None:
            assert v.lo >= 0 and v.hi <= 255, (v.lo, v.hi)
            v.u8 = self.op("Cast", v.i32, to=TensorProto.UINT8)
        return v.u8

    def _new(self, like, lo, hi, op, *ins):
        if lo < -2 ** 31 or hi >= 2 ** 31:
            raise OverflowError(f"{op} has the range {lo}..{hi}")
        return Val(like.h, like.w, lo, hi, i32=self.op(op, *ins))

    def add(self, a, b):
        if not isinstance(b, Val):
            return a if b == 0 else self._new(a, a.lo + b, a.hi + b, "Add", self.int(a), self.const(b))
        if a.size != b.size:
            raise ValueError(f"planes of {a.size} and {b.size}")
        return self._new(a, a.lo + b.lo, a.hi + b.hi, "Add", self.int(a), self.int(b))

    def sub(self, a, b):
        return self._new(a, a.lo - b.hi, a.hi - b.lo, "Sub", self.int(a), self.int(b))

    def mul(self, a, k):
        if isinstance(k, Val):
            ends = [x * y for x in (a.lo, a.hi) for y in (k.lo, k.hi)]
            return self._new(a, min(ends), max(ends), "Mul", self.int(a), self.int(k))
        if k == 1:
            return a
        return self._new(a, min(a.lo * k, a.hi * k), max(a.lo * k, a.hi * k), "Mul", self.int(a), self.const(k))

    def sum(self, terms, plus=0):
        """The sum of weight * image over (image, weight), and a number."""
        s = None
        for v, k in terms:
            if k:
                t = self.mul(v, int(k))
                s = t if s is None else self.add(s, t)
        if s is None:
            v = terms[0][0]
            s = self._new(v, 0, 0, "Mul", self.int(v), self.const(0))
        return self.add(s, plus)

    def div(self, a, k):
        """Rounded down. Div rounds to 0, so a negative dividend is moved up first and the quotient back down."""
        if k == 1:
            return a
        up = -(a.lo // k) if a.lo < 0 else 0
        a = self.add(a, up * k)
        return self.add(self._new(a, a.lo // k, a.hi // k, "Div", self.int(a), self.const(k)), -up)

    def shr(self, a, s):
        return self.div(a, 1 << s)

    def clamp(self, a, lo=0, hi=255):
        if a.hi > hi:
            a = self._new(a, min(a.lo, hi), hi, "Min", self.int(a), self.const(hi))
        if a.lo < lo:
            a = self._new(a, lo, max(a.hi, lo), "Max", self.int(a), self.const(lo))
        return a

    def max(self, a, b):
        return self._new(a, max(a.lo, b.lo), max(a.hi, b.hi), "Max", self.int(a), self.int(b))

    def min(self, a, b):
        return self._new(a, min(a.lo, b.lo), min(a.hi, b.hi), "Min", self.int(a), self.int(b))

    def where(self, op, a, b, yes, no):
        """yes where `a op b` (Equal, Greater; b may be a number), else no (an image or a number)."""
        test = self.op(op, self.int(a), self.int(b) if isinstance(b, Val) else self.const(b))
        ends = [(x.lo, x.hi) if isinstance(x, Val) else (x, x) for x in (yes, no)]
        ins = [self.int(x) if isinstance(x, Val) else self.const(x) for x in (yes, no)]
        return self._new(a, min(e[0] for e in ends), max(e[1] for e in ends), "Where", test, *ins)

    def above(self, a, b, yes, no):
        """yes where a > b, else no: Reals or numbers a and b, images yes and no."""
        x, y = (v.name if isinstance(v, Real) else self.const(v, np.float32) for v in (a, b))
        return self._new(yes, min(yes.lo, no.lo), max(yes.hi, no.hi), "Where", self.op("Greater", x, y), self.int(yes), self.int(no))

    def table(self, values, a):
        """values[a], for a table of numbers."""
        assert a.lo >= 0 and a.hi < len(values)
        seen = values[a.lo:a.hi + 1]
        return self._new(a, min(seen), max(seen), "Gather", self.const(values), self.int(a))

    def real_table(self, values, a):
        """values[a] as a Real, for a table of float32."""
        values = np.asarray(values, dtype=np.float32)
        assert a.lo >= 0 and a.hi < len(values)
        seen = values[a.lo:a.hi + 1]
        return Real(self, a.h, a.w, self.op("Gather", self.const(values, np.float32), self.int(a)), seen.min(), seen.max())

    def real_where(self, op, a, b, yes, no):
        """The Real yes where `a op b` for images or numbers of integers, else the Real no."""
        test = self.op(op, self.int(a), self.int(b) if isinstance(b, Val) else self.const(b))
        return Real(self, yes.h, yes.w, self.op("Where", test, yes.name, no.name), min(yes.lo, no.lo), max(yes.hi, no.hi))

    def over(self, a, b, most=None):
        """a / b rounded down, for images a >= 0 and b > 0. most: what it can be at most, if that is known better than from their ranges."""
        if b.lo == b.hi:
            return self.div(a, b.lo)
        assert a.lo >= 0 and b.lo > 0
        most = a.hi // b.lo if most is None else most
        q = (self.real(a) / self.real(b)).min(most)
        q = Val(a.h, a.w, 0, most, i32=self.op("Cast", q.name, to=TensorProto.INT32))
        if a.hi > 2 ** 24 or b.hi > 2 ** 16 or most > 255:  # else no quotient is so near below a whole number that it is rounded to it
            assert most < 2 ** 21, most
            rest = self.sub(a, self.mul(q, b))  # from -b to 2 * b
            q = self.add(q, self.sub(self.where("Greater", b, rest, 0, 1), self.where("Greater", self.mul(rest, -1), 0, 1, 0)))
            q = self.clamp(q, 0, most)
        return q

    # --- rows and columns: axis 2 or 3

    def pick(self, a, axis, index):
        index = [int(i) for i in index]
        n = a.size[axis - 2]
        if index == list(range(n)):
            return a
        assert min(index) >= 0 and max(index) < n
        steps = {b - c for b, c in zip(index[1:], index)}
        x = a.u8 if a.u8 is not None else a.i32
        if len(steps) <= 1 and min(steps, default=1) > 0:
            step = min(steps, default=1)
            got = self.op("Slice", x, *(self.const([v], np.int64) for v in (index[0], index[-1] + 1, axis, step)))
        else:
            got = self.op("Gather", x, self.const(index, np.int64), axis=axis)
        h, w = (len(index), a.w) if axis == 2 else (a.h, len(index))
        return Val(h, w, a.lo, a.hi, **{"u8" if a.u8 is not None else "i32": got})

    def fir(self, a, axis, at, weights, plus=0, each=0):
        """For each row (axis 2) or column (axis 3) i of the result, the sum of weights[i][j] * a[at[i][j]], and a number.
        each: every product is divided by 2^each, rounded down, before it is added."""
        at, weights = np.asarray(at), np.asarray(weights, dtype=np.int64)
        at = np.clip(at, 0, a.size[axis - 2] - 1)
        products = np.sort(np.stack([weights * a.lo, weights * a.hi]), 0)
        ends = products >> each
        lo, hi = (int(v) for v in (ends[0].sum(1).min() + plus, ends[1].sum(1).max() + plus))
        s = None
        for j in range(at.shape[1]):
            w = weights[:, j]
            if not w.any():
                continue
            t = self.pick(a, axis, at[:, j])
            if (w == w[0]).all():
                t = self.mul(t, int(w[0]))
            else:
                k = self.const(w.reshape((1, 1, -1, 1) if axis == 2 else (1, 1, 1, -1)))
                t = self._new(t, int(products[0][:, j].min()), int(products[1][:, j].max()), "Mul", self.int(t), k)
            if each:
                t = self.shr(t, each)
            if s is not None:  # what each row sums to is known better than from the ranges of the products
                t = self._new(t, int(ends[0][:, :j + 1].sum(1).min()), int(ends[1][:, :j + 1].sum(1).max()), "Add", self.int(s), self.int(t))
            s = t
        s = self.add(s, plus)
        s.lo, s.hi = max(s.lo, lo), min(s.hi, hi)
        return s

    def stack(self, a, b):
        """a above b."""
        return Val(a.h + b.h, a.w, min(a.lo, b.lo), max(a.hi, b.hi), u8=self.op("Concat", self.byte(a), self.byte(b), axis=2))

    def beside(self, *vals):
        """Images from left to right."""
        if len(vals) == 1:
            return vals[0]
        return Val(vals[0].h, sum(v.w for v in vals), min(v.lo for v in vals), max(v.hi for v in vals),
                   u8=self.op("Concat", *(self.byte(v) for v in vals), axis=3))

    # --- float32

    def real(self, v):
        """The image as a Real."""
        return Real(self, v.h, v.w, self.op("Cast", self.int(v), to=TensorProto.FLOAT), v.lo, v.hi)


class Real:
    """An image of float32 with its least and greatest value: + - * / with images and numbers, each rounded once, as in C."""
    __array_ufunc__ = None  # numpy's numbers leave the operation to us

    def __init__(self, g, h, w, name, lo, hi):
        self.g, self.h, self.w, self.name, self.lo, self.hi = g, h, w, name, float(np.float32(lo)), float(np.float32(hi))
        if not np.isfinite([self.lo, self.hi]).all():
            raise OverflowError("a float that may be infinite")

    def _with(self, op, b, f, swap=False):
        """f: the operation on numbers. Rounding keeps the order, so the rounded ends are the ends of what is rounded."""
        if not isinstance(b, Real):
            b = Real(self.g, self.h, self.w, self.g.const(b, np.float32), b, b)
        a, b = (b, self) if swap else (self, b)
        ends = [f(x, y) for x in (a.lo, a.hi) for y in (b.lo, b.hi)]
        return Real(self.g, self.h, self.w, self.g.op(op, a.name, b.name), min(ends), max(ends))

    def __add__(self, b):
        return self._with("Add", b, lambda x, y: x + y)

    def __mul__(self, b):
        return self._with("Mul", b, lambda x, y: x * y)

    def __sub__(self, b):
        return self._with("Sub", b, lambda x, y: x - y)

    def __rsub__(self, b):
        return self._with("Sub", b, lambda x, y: x - y, True)

    def __truediv__(self, b):
        if (b.lo <= 0 <= b.hi) if isinstance(b, Real) else b == 0:
            raise ZeroDivisionError("a divisor that may be 0")
        return self._with("Div", b, lambda x, y: x / y)

    __radd__, __rmul__ = __add__, __mul__

    def min(self, b):
        return self._with("Min", b, min)

    def max(self, b):
        return self._with("Max", b, max)

    def clip(self, lo, hi):
        return self.max(lo).min(hi)

    def square(self):
        most = max(self.lo ** 2, self.hi ** 2)
        return Real(self.g, self.h, self.w, self.g.op("Mul", self.name, self.name), 0 if self.lo <= 0 <= self.hi else min(self.lo ** 2, self.hi ** 2), most)

    def sqrt(self):
        assert self.lo >= 0
        return Real(self.g, self.h, self.w, self.g.op("Sqrt", self.name), self.lo ** .5, self.hi ** .5)

    def byte(self):
        """What av_clip_uint8 of it is: towards 0, and cut to 0..255."""
        a = self.clip(0, 255)
        return Val(self.h, self.w, int(a.lo), int(a.hi), i32=self.g.op("Cast", a.name, to=TensorProto.INT32))

    def round(self):
        """lrintf of a number below 2^22, of either sign."""
        assert -2 ** 22 < self.lo and self.hi < 2 ** 22
        a = self + 1.5 * 2.0 ** 23 - 1.5 * 2.0 ** 23
        return Val(self.h, self.w, round(self.lo), round(self.hi), i32=self.g.op("Cast", a.name, to=TensorProto.INT32))

    def nearest(self):
        """lrintf, with halves to the even neighbour, cut to 0..255: above 2^23 a float has no fraction."""
        return (self.clip(0, 255) + 2.0 ** 23 - 2.0 ** 23).byte()
