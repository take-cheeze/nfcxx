"""Exact integer arithmetic on images, written as ai.onnx operators: what colour conversions and resizing are made of.

A Val is an image [1, 1, H, W] of int32 whose least and greatest value are known, so that a sum that could leave int32 and
a cast that could cut a value are errors here and not wrong pixels. scripts/vision_resize.py (OpenCV) and
scripts/vision_swscale.py (ffmpeg) write their functions with it; scripts/vision_onnx.py makes nodes and models of them.
A Val may also be of int64 (Ints.long), and a Real is an image of float32 or double.
Nothing here is proved, unlike lean/Vision: tests/lean-pathb/vision/front.py compares it with OpenCV and ffmpeg.
"""
import math

import numpy as np
from onnx import TensorProto, helper, numpy_helper


class Val:
    """i32: its int32 value's name, or if it is long, the int64 one's."""

    def __init__(self, h, w, lo=0, hi=255, u8=None, i32=None, long=False):
        self.h, self.w, self.lo, self.hi, self.u8, self.i32, self.long = h, w, int(lo), int(hi), u8, i32, long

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

    def long(self, v):
        """The same in int64: what is made of it may leave int32."""
        return v if v.long else Val(v.h, v.w, v.lo, v.hi, i32=self.op("Cast", self.int(v), to=TensorProto.INT64), long=True)

    def short(self, v):
        if not v.long:
            return v
        assert v.lo >= -2 ** 31 and v.hi < 2 ** 31, (v.lo, v.hi)
        return Val(v.h, v.w, v.lo, v.hi, i32=self.op("Cast", v.i32, to=TensorProto.INT32))

    def _new(self, like, lo, hi, op, *ins, long=False):
        """ins: names, or images and numbers, which are brought to one type."""
        if any(not isinstance(i, str) for i in ins):
            long = any(isinstance(i, Val) and i.long for i in ins)
            ins = [i if isinstance(i, str) else self.int(self.long(i) if long else i) if isinstance(i, Val) else
                   self.const(i, np.int64 if long else np.int32) for i in ins]
        if lo < -2 ** (63 if long else 31) or hi >= 2 ** (63 if long else 31):
            raise OverflowError(f"{op} has the range {lo}..{hi}")
        return Val(like.h, like.w, lo, hi, i32=self.op(op, *ins), long=long)

    def add(self, a, b):
        if not isinstance(b, Val):
            return a if b == 0 else self._new(a, a.lo + b, a.hi + b, "Add", a, b)
        if a.size != b.size:
            raise ValueError(f"planes of {a.size} and {b.size}")
        return self._new(a, a.lo + b.lo, a.hi + b.hi, "Add", a, b)

    def sub(self, a, b):
        return self._new(a, a.lo - b.hi, a.hi - b.lo, "Sub", a, b)

    def counts(self, index, bins):
        """A row of `bins` numbers: how many pixels of the image `index` have each of them (ONNX ScatterElements, adding)."""
        assert 0 <= index.lo and index.hi < bins and not index.long
        n = index.h * index.w
        at = self.op("Reshape", self.op("Cast", self.int(index), to=TensorProto.INT64), self.const([1, 1, 1, -1], np.int64))
        zero, one = (helper.make_tensor("v", TensorProto.INT32, [1], [v]) for v in (0, 1))
        got = self.op("ScatterElements", self.op("ConstantOfShape", self.const([1, 1, 1, bins], np.int64), value=zero), at,
                      self.op("ConstantOfShape", self.const([1, 1, 1, n], np.int64), value=one), axis=3, reduction="add")
        return Val(1, bins, 0, n, i32=got)

    def cumsum(self, a, axis, before=False):
        """The running sum along the rows (axis 3) or down the columns (2). before: of the places before a pixel, not with it."""
        n = a.size[axis - 2]
        lo, hi = min(a.lo, 0) * n, max(a.hi, 0) * n
        if a.long or lo < -2 ** 31 or hi >= 2 ** 31:
            raise OverflowError(f"CumSum has the range {lo}..{hi}")
        got = self.op("CumSum", self.int(a), self.const(axis, np.int64), exclusive=int(before))
        return Val(a.h, a.w, lo, hi, i32=got)

    def recur(self, v, axis, table):
        """What goes along the rows (axis 3) or down the columns (2): r = v at the first place, then
        r = v + table[(r before - v + 65536) // 16]. v and r are 0 to 65535 (the caller's table must keep r there), the table has
        8192 numbers. An ONNX Scan, whose state is -1 before the first place; host_image knows this body."""
        assert axis in (2, 3) and v.lo >= 0 and v.hi <= 65535 and len(table) == 8192
        lo, hi = max(0, v.lo + min(table)), min(65535, v.hi + max(table))
        x, n = self.int(v), v.size[3 - axis]  # n: the places of the state
        self.count += 1
        name = f"{self.prefix}s{self.count}"

        def shaped(what, dims):
            return helper.make_tensor_value_info(f"{name}_{what}", TensorProto.INT32, dims)

        def node(op, ins, out):
            return helper.make_node(op, [f"{name}_{i}" for i in ins], [f"{name}_{out}"])
        inits = [numpy_helper.from_array(np.asarray(value, np.int32), f"{name}_{what}") for what, value in
                 (("zero", 0), ("bias", 65536), ("step", 16), ("table", table))]
        body = helper.make_graph(
            [node("Less", ("r", "zero"), "first"), node("Sub", ("r", "x"), "d"), node("Add", ("d", "bias"), "e"), node("Div", ("e", "step"), "i"),
             node("Gather", ("table", "i"), "t"), node("Add", ("x", "t"), "f"), node("Where", ("first", "x", "f"), "new"),
             node("Identity", ("new",), "out")],
            name, [shaped("r", [1, 1, n]), shaped("x", [1, 1, n])], [shaped("new", [1, 1, n]), shaped("out", [1, 1, n])], inits)
        out = f"{self.prefix}n{self.count}"
        self.nodes.append(helper.make_node("Scan", [self.const(np.full((1, 1, n), -1)), x], [f"{out}_last", out], body=body,
                                           num_scan_inputs=1, scan_input_axes=[axis], scan_output_axes=[axis]))
        return Val(v.h, v.w, lo, hi, i32=out)

    def _float_body(self, what, dims):
        return helper.make_tensor_value_info(what, TensorProto.FLOAT, dims)

    def lrec(self, u, a, axis, back=False):
        """What goes along the rows (axis 3) or down the columns (2), or backwards (back): r = u at the first place, then
        r = u + a * r, in float32 rounded in that order. u and a are Reals, a from 0 to below 1 and 0 at the first place.
        An ONNX Scan from a state of zeros; host_image knows this body."""
        assert axis in (2, 3) and u.dtype is np.float32 and a.dtype is np.float32 and 0 <= a.lo and a.hi < 1
        n = [u.w, u.h][axis - 2]  # the places of the state
        self.count += 1
        name = f"{self.prefix}s{self.count}"

        def node(op, ins, out):
            return helper.make_node(op, [f"{name}_{i}" for i in ins], [f"{name}_{out}"])
        state = [1, 1, n]
        body = helper.make_graph(
            [node("Mul", ("a", "r"), "m"), node("Add", ("u", "m"), "new"), node("Identity", ("new",), "out")],
            name, [self._float_body(f"{name}_{i}", state) for i in ("r", "u", "a")],
            [self._float_body(f"{name}_{i}", state) for i in ("new", "out")])
        out = f"{self.prefix}n{self.count}"
        way = [int(back)]
        self.nodes.append(helper.make_node(
            "Scan", [self.const(np.zeros(state, np.float32), np.float32), u.name, a.name], [f"{out}_last", out], body=body,
            num_scan_inputs=2, scan_input_axes=[axis, axis], scan_input_directions=way * 2, scan_output_axes=[axis],
            scan_output_directions=way))
        return Real(self, u.h, u.w, out, u.lo if u.lo >= 0 else -1e30, max(u.hi, 0) / (1 - a.hi) * 1.01)

    def dblur_rows(self, s, first, b0, b1, q, c, xback, yback):
        """vf_dblur.c's recursion over the rows s, down (up: yback) from the row `first` before them, each along x (backwards:
        xback): f = b0 s + b1 p + g and g = q f + c p, with p the row before; at the first place g = q s + c s. A Scan over
        the rows whose body is a Scan along a row; host_image knows these bodies."""
        assert first.h == 1 and first.w == s.w and s.dtype is np.float32
        w = s.w
        self.count += 1
        name = f"{self.prefix}s{self.count}"

        def node(op, ins, out, **attrs):
            return helper.make_node(op, [f"{name}_{i}" for i in ins], [f"{name}_{out}"], **attrs)
        inits = [numpy_helper.from_array(np.asarray(value, dtype), f"{name}_{what}") for what, value, dtype in
                 (("b0", b0, np.float32), ("b1", b1, np.float32), ("q", q, np.float32), ("c", c, np.float32),
                  ("shift", [w + x if x == (w - 1 if xback else 0) else x + (1 if xback else -1) for x in range(w)], np.int64),
                  ("at", w - 1 if xback else 0, np.int64))]
        inner = helper.make_graph(
            [node("Mul", ("q", "f_"), "h"), node("Add", ("h", "Bx"), "g"), node("Add", ("Ax", "g"), "f"), node("Identity", ("f",), "fo")],
            f"{name}_in", [self._float_body(f"{name}_{i}", [1, 1]) for i in ("f_", "Ax", "Bx")],
            [self._float_body(f"{name}_{i}", [1, 1]) for i in ("f", "fo")])
        body = helper.make_graph(
            [node("Mul", ("b0", "s"), "m0"), node("Mul", ("b1", "p"), "m1"), node("Add", ("m0", "m1"), "A"),
             node("Concat", ("p", "s"), "both", axis=2), node("Gather", ("both", "shift"), "left", axis=2), node("Mul", ("c", "left"), "B"),
             node("Gather", ("s", "at"), "start", axis=2),
             helper.make_node("Scan", [f"{name}_start", f"{name}_A", f"{name}_B"], [f"{name}_end", f"{name}_row"], body=inner,
                              num_scan_inputs=2, scan_input_axes=[2, 2], scan_input_directions=[int(xback)] * 2,
                              scan_output_axes=[2], scan_output_directions=[int(xback)]),
             node("Identity", ("row",), "out")],
            name, [self._float_body(f"{name}_{i}", [1, 1, w]) for i in ("p", "s")],
            [self._float_body(f"{name}_{i}", [1, 1, w]) for i in ("row", "out")], inits)
        out = f"{self.prefix}n{self.count}"
        start = self.op("Reshape", first.name, self.const([1, 1, w], np.int64))
        self.nodes.append(helper.make_node(
            "Scan", [start, s.name], [f"{out}_last", out], body=body, num_scan_inputs=1, scan_input_axes=[2],
            scan_input_directions=[int(yback)], scan_output_axes=[2], scan_output_directions=[int(yback)]))
        return Real(self, s.h, w, out, -1e30, 1e30)

    def mul(self, a, k):
        if isinstance(k, Val):
            ends = [x * y for x in (a.lo, a.hi) for y in (k.lo, k.hi)]
            return self._new(a, min(ends), max(ends), "Mul", a, k)
        if k == 1:
            return a
        return self._new(a, min(a.lo * k, a.hi * k), max(a.lo * k, a.hi * k), "Mul", a, k)

    def sum(self, terms, plus=0):
        """The sum of weight * image over (image, weight), and a number."""
        s = None
        for v, k in terms:
            if k:
                t = self.mul(v, int(k))
                s = t if s is None else self.add(s, t)
        if s is None:
            v = terms[0][0]
            s = self._new(v, 0, 0, "Mul", v, 0)
        return self.add(s, plus)

    def div(self, a, k):
        """Rounded down. Div rounds to 0, so a negative dividend is moved up first and the quotient back down."""
        if k == 1:
            return a
        up = -(a.lo // k) if a.lo < 0 else 0
        a = self.add(a, up * k)
        return self.add(self._new(a, a.lo // k, a.hi // k, "Div", a, k), -up)

    def shr(self, a, s):
        return self.div(a, 1 << s)

    def clamp(self, a, lo=0, hi=255):
        if a.hi > hi:
            a = self._new(a, min(a.lo, hi), hi, "Min", a, hi)
        if a.lo < lo:
            a = self._new(a, lo, max(a.hi, lo), "Max", a, lo)
        return a

    def max(self, a, b):
        return self._new(a, max(a.lo, b.lo), max(a.hi, b.hi), "Max", a, b)

    def min(self, a, b):
        return self._new(a, min(a.lo, b.lo), min(a.hi, b.hi), "Min", a, b)

    def where(self, op, a, b, yes, no):
        """yes where `a op b` (Equal, Greater; b may be a number), else no (an image or a number)."""
        ends = [(x.lo, x.hi) if isinstance(x, Val) else (x, x) for x in (yes, no)]
        return self._new(a, min(e[0] for e in ends), max(e[1] for e in ends), "Where", self._test(op, a, b), yes, no)

    def _test(self, op, a, b):
        long = a.long or isinstance(b, Val) and b.long
        a, b = (self.int(self.long(x) if long else x) if isinstance(x, Val) else self.const(x, np.int64 if long else np.int32) for x in (a, b))
        return self.op(op, a, b)

    def above(self, a, b, yes, no):
        """yes where a > b, else no: Reals or numbers a and b, images yes and no."""
        kind = next(v.dtype for v in (a, b) if isinstance(v, Real))
        x, y = (v.name if isinstance(v, Real) else self.const(v, kind) for v in (a, b))
        ends = [(v.lo, v.hi) if isinstance(v, Val) else (v, v) for v in (yes, no)]
        like = next(v for v in (yes, no, a, b) if isinstance(v, (Val, Real)))
        return self._new(like, min(e[0] for e in ends), max(e[1] for e in ends), "Where", self.op("Greater", x, y), yes, no)

    def table(self, values, a):
        """values[a], for a table of numbers."""
        assert a.lo >= 0 and a.hi < len(values)
        seen = values[a.lo:a.hi + 1]
        return self._new(a, min(seen), max(seen), "Gather", self.const(values), self.int(a))

    def real_table(self, values, a, dtype=np.float32):
        """values[a] as a Real, for a table of float32 or double."""
        values = np.asarray(values, dtype=dtype)
        assert a.lo >= 0 and a.hi < len(values)
        seen = values[a.lo:a.hi + 1]
        return Real(self, a.h, a.w, self.op("Gather", self.const(values, dtype), self.int(a)), seen.min(), seen.max(), dtype)

    def real_above(self, a, b, yes, no):
        """The Real yes where a > b, else the Real no; one of a and b, and of yes and no, may be a number."""
        kind = next(v.dtype for v in (a, b) if isinstance(v, Real))
        x, y = (v.name if isinstance(v, Real) else self.const(v, kind) for v in (a, b))
        like = yes if isinstance(yes, Real) else no
        yes, no = (v if isinstance(v, Real) else Real(self, like.h, like.w, self.const(v, like.dtype), v, v, like.dtype) for v in (yes, no))
        return like._made(self.op("Where", self.op("Greater", x, y), yes.name, no.name), min(yes.lo, no.lo), max(yes.hi, no.hi))

    def real_where(self, op, a, b, yes, no):
        """The Real yes where `a op b` for images or numbers of integers, else the Real no."""
        return Real(self, yes.h, yes.w, self.op("Where", self._test(op, a, b), yes.name, no.name), min(yes.lo, no.lo), max(yes.hi, no.hi), yes.dtype)

    # --- places

    def plane(self, values):
        """An image of given numbers [H, W]: a row or a column of numbers if that is all they are."""
        values = np.asarray(values)
        lo, hi = int(values.min()), int(values.max())
        if (values == values[:1]).all():
            return self.cols(values[0], len(values))
        if (values == values[:, :1]).all():
            return self.rows(values[:, 0], values.shape[1])
        shape = (1, 1, *values.shape)
        if hi - lo < 256:  # a byte for each
            return self.add(Val(*values.shape, 0, hi - lo, u8=self.const((values - lo).reshape(shape), np.uint8)), lo)
        return Val(*values.shape, lo, hi, i32=self.const(values.reshape(shape)))

    def real_plane(self, values):
        """An image of given float32 or doubles [H, W]."""
        values = np.asarray(values)
        return Real(self, *values.shape, self.const(values.reshape(1, 1, *values.shape), values.dtype), values.min(), values.max(), values.dtype.type)

    def _spread(self, values, shape, h, w, dtype):
        values = np.asarray(values)
        return self.op("Expand", self.const(values.reshape(shape), dtype), self.const([1, 1, h, w], np.int64)), values.min(), values.max()

    def rows(self, values, w):
        """An image whose rows have one number each."""
        got, lo, hi = self._spread(values, (1, 1, -1, 1), len(values), w, np.int32)
        return Val(len(values), w, lo, hi, i32=got)

    def cols(self, values, h):
        """An image whose columns have one number each."""
        got, lo, hi = self._spread(values, (1, 1, 1, -1), h, len(values), np.int32)
        return Val(h, len(values), lo, hi, i32=got)

    def real_rows(self, values, w, dtype=np.float64):
        got, lo, hi = self._spread(values, (1, 1, -1, 1), len(values), w, dtype)
        return Real(self, len(values), w, got, lo, hi, dtype)

    def real_cols(self, values, h, dtype=np.float64):
        got, lo, hi = self._spread(values, (1, 1, 1, -1), h, len(values), dtype)
        return Real(self, h, len(values), got, lo, hi, dtype)

    def at(self, a, y, x):
        """The pixels of a in the rows y and columns x, images of numbers inside of it."""
        assert 0 <= y.lo and y.hi < a.h and 0 <= x.lo and x.hi < a.w, ((y.lo, y.hi, a.h), (x.lo, x.hi, a.w))
        return self.taken(a, self.add(self.mul(self.short(y), a.w), self.short(x)))

    def taken(self, a, index):
        """The pixels of a at places that are counted along its rows."""
        assert 0 <= index.lo and index.hi < a.h * a.w and not a.long
        got = self.op("Gather", self.op("Reshape", a.u8 if a.u8 is not None else a.i32, self.const([-1], np.int64)), self.int(self.short(index)), axis=0)
        return Val(index.h, index.w, a.lo, a.hi, **{"u8" if a.u8 is not None else "i32": got})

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
        """These rows or columns of an image or a Real."""
        if isinstance(a, Real):
            v = self.pick(Val(a.h, a.w, i32=a.name), axis, index)
            return Real(self, v.h, v.w, v.i32, a.lo, a.hi, a.dtype)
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

    def real(self, v, dtype=np.float32):
        """The image as a Real."""
        return Real(self, v.h, v.w, self.op("Cast", self.int(v), to=TYPE[dtype]), v.lo, v.hi, dtype)


TYPE = {np.float32: TensorProto.FLOAT, np.float64: TensorProto.DOUBLE}


class Real:
    """An image of float32 or double with its least and greatest value: + - * / with images and numbers, each rounded once, as in C."""
    __array_ufunc__ = None  # numpy's numbers leave the operation to us

    def __init__(self, g, h, w, name, lo, hi, dtype=np.float32):
        self.g, self.h, self.w, self.name, self.lo, self.hi, self.dtype = g, h, w, name, float(dtype(lo)), float(dtype(hi)), dtype
        if not np.isfinite([self.lo, self.hi]).all():
            raise OverflowError("a float that may be infinite")

    def _with(self, op, b, f, swap=False):
        """f: the operation on numbers. Rounding keeps the order, so the rounded ends are the ends of what is rounded."""
        if not isinstance(b, Real):
            b = Real(self.g, self.h, self.w, self.g.const(b, self.dtype), b, b, self.dtype)
        assert self.dtype is b.dtype
        a, b = (b, self) if swap else (self, b)
        ends = [f(x, y) for x in (a.lo, a.hi) for y in (b.lo, b.hi)]
        return self._made(self.g.op(op, a.name, b.name), min(ends), max(ends))

    def _made(self, name, lo, hi, dtype=None):
        return Real(self.g, self.h, self.w, name, lo, hi, dtype or self.dtype)

    def to(self, dtype):
        """Rounded to float32, or the same as a double."""
        return self if dtype is self.dtype else self._made(self.g.op("Cast", self.name, to=TYPE[dtype]), self.lo, self.hi, dtype)

    def floor(self):
        return self._made(self.g.op("Floor", self.name), math.floor(self.lo), math.floor(self.hi))

    def int(self):
        """(int) of it, towards 0; in int64 if that is needed."""
        lo, hi = int(self.lo), int(self.hi)
        long = lo < -2 ** 31 or hi >= 2 ** 31
        assert -2 ** 63 <= lo and hi < 2 ** 63
        return Val(self.h, self.w, lo, hi, i32=self.g.op("Cast", self.name, to=TensorProto.INT64 if long else TensorProto.INT32), long=long)

    def lrint(self):
        """The nearest whole number, halves to the even one."""
        return self._made(self.g.op("Round", self.name), round(self.lo), round(self.hi)).int()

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
        return self._made(self.g.op("Mul", self.name, self.name), 0 if self.lo <= 0 <= self.hi else min(self.lo ** 2, self.hi ** 2), most)

    def sqrt(self):
        assert self.lo >= 0
        return self._made(self.g.op("Sqrt", self.name), self.lo ** .5, self.hi ** .5)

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
