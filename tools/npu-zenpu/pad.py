"""Dynamic shapes by padding: one graph of fixed shapes for every size of a symbolic dimension up to a bound.

`padded(model, {"sequence_length": 128})` gives a `Padded`: the model at the bound, rewritten so that what stands in the padding
never reaches a valid value. Each axis of each tensor is followed as the `Prefix`es and `Joined` lengths it is made of, and an
operator that mixes along such an axis (Softmax, MatMul, a mean, a convolution's window) gets its padding filled with what
has no effect there. The masks are inputs of the graph, which `Padded.feed` computes from the sizes of the arrays it gets;
`Padded.crop` cuts the outputs.

Nothing is assumed about an operator without a rule: it is refused if its axis is padded. The model is also folded at smaller
sizes (probes), and every shape the rules derive and every constant has to agree with those.
"""
import json
import math
from dataclasses import dataclass

import numpy as np
import onnx
from onnx import helper as h
from onnx import numpy_helper

import lower
import ov_ir

BIG = 6e4  # fp16 ends at 65504


class Unsupported(NotImplementedError):
    pass


@dataclass(frozen=True)
class Prefix:
    """The first lengths[i] of `size` are valid when `symbol` has the i-th of its sizes."""
    symbol: str
    lengths: tuple
    size: int

    def valid(self, at):
        return np.arange(self.size) < self.lengths[at[self.symbol]]


@dataclass(frozen=True)
class Joined:
    """Axes one behind the other, as Concat makes them."""
    axes: tuple

    @property
    def size(self):
        return sum(size(a) for a in self.axes)

    def valid(self, at):
        return np.concatenate([valid(a, at) for a in self.axes])


# An axis is a tuple of factors, the slowest first: numbers (all valid), Prefix, Joined.

def size(axis):
    return math.prod(f if isinstance(f, int) else f.size for f in axis)


def valid(axis, at):
    m = np.ones(1, bool)
    for f in axis:
        m = np.logical_and.outer(m, np.ones(f, bool) if isinstance(f, int) else f.valid(at)).reshape(-1)
    return m


def dynamic(axis):
    return any(not isinstance(f, int) for f in axis)


def canonical(factors):
    out = []
    for f in factors:
        if f == 1:
            continue
        if isinstance(f, int) and out and isinstance(out[-1], int):
            out[-1] *= f
        elif isinstance(f, int) and out and isinstance(out[-1], Prefix):
            p = out[-1]
            out[-1] = Prefix(p.symbol, tuple(n * f for n in p.lengths), p.size * f)
        else:
            out.append(f)
    return tuple(out)


def regroup(axes, shape):
    """The axes after a Reshape to `shape`."""
    left, out = [f for a in axes for f in a][::-1], []
    if math.prod(map(size, axes)) != math.prod(shape):
        raise Unsupported("a Reshape to %s, written into the file for one size of the input" % list(shape))
    for want in shape:
        got = []
        while want > 1:
            if not left:
                raise Unsupported("a Reshape to %s" % list(shape))
            f = left.pop()
            n = size((f,))
            if want % n == 0:
                got.append(f)
                want //= n
            elif n % want == 0 and (isinstance(f, int) or isinstance(f, Prefix) and all(
                    m % (n // want) == 0 for m in f.lengths)):
                k = n // want
                got.append(want if isinstance(f, int) else Prefix(f.symbol, tuple(m // k for m in f.lengths), want))
                left.append(k)
                want = 1
            else:
                raise Unsupported("a Reshape to %s across a padded axis" % list(shape))
        out.append(canonical(got))
    if left:
        raise Unsupported("a Reshape to %s" % list(shape))
    return out


# What the host computes for a run: a spec is (kind, axis, ...), all plain data so that it can be stored beside a blob.

def value_of(spec, at):
    kind, axis = spec[:2]
    if kind == "size":  # of the bound, over the valid: turns a mean over all into the mean over the valid
        v = valid(axis, at)
        return np.float32([v.size / max(v.sum(), 1)])
    v = valid(axis, at)
    if kind == "mask":
        return v.astype(np.float32)
    if kind == "bias":
        return np.where(v, 0, -BIG).astype(np.float32)
    where = np.flatnonzero(v)
    if kind == "at":  # positions counted from the end, or from the start behind a gap
        return np.int32([where[i] if -len(where) <= i < len(where) else 0 for i in spec[2]])
    if kind == "rest":  # the reverse of the mask
        return (~v).astype(np.float32)
    if kind == "hot":  # 1 at the k-th place behind the valid ones, on an axis of `size` where these begin at `lead`
        k, lead, n = spec[2:]
        return (np.arange(n) == lead + len(where) + k).astype(np.float32)
    raise ValueError(kind)


def plain(x):
    if isinstance(x, Prefix):
        return {"symbol": x.symbol, "lengths": list(x.lengths), "size": x.size}
    if isinstance(x, Joined):
        return {"joined": [plain(a) for a in x.axes]}
    return [plain(i) for i in x] if isinstance(x, (tuple, list)) else x


def parsed(x):
    if isinstance(x, dict):
        return Joined(tuple(parsed(a) for a in x["joined"])) if "joined" in x else Prefix(
            x["symbol"], tuple(x["lengths"]), x["size"])
    return tuple(parsed(i) for i in x) if isinstance(x, list) else x


class Padded:
    """`model` (onnx, None when loaded beside a blob); `inputs` and `outputs` {name: axes}; `extra` {input: spec}; `sizes`
    {symbol: the sizes it can have}."""

    def __init__(self, model, inputs, outputs, extra, sizes):
        self.model, self.inputs, self.outputs, self.extra, self.sizes = model, inputs, outputs, extra, sizes

    def dump(self, path):
        with open(path, "w") as f:
            json.dump({k: {n: plain(v) for n, v in getattr(self, k).items()} for k in ("inputs", "outputs", "extra", "sizes")}, f)

    @staticmethod
    def load(path):
        with open(path) as f:
            d = json.load(f)
        return Padded(None, *({n: parsed(v) for n, v in d[k].items()} for k in ("inputs", "outputs", "extra", "sizes")))

    def at(self, arrays):
        """{symbol: index of its size}, from the shapes of the inputs"""
        at = {}
        for name, axes in self.inputs.items():
            if arrays[name].ndim != len(axes):
                raise ValueError("%s has %d axes, not %d" % (name, len(axes), arrays[name].ndim))
            for d, axis in enumerate(axes):
                if not dynamic(axis):
                    if arrays[name].shape[d] != size(axis):
                        raise ValueError("%s: its axis %d has %d, not %d" % (name, d, size(axis), arrays[name].shape[d]))
                    continue
                n, p = arrays[name].shape[d], axis[0]
                if n not in p.lengths:
                    raise ValueError("%s: %s can be %s, not %d" % (name, p.symbol, (
                        "%d to %d by %d" % (*p.lengths[1:2], p.lengths[-1], p.lengths[1])), n))
                if at.setdefault(p.symbol, p.lengths.index(n)) != p.lengths.index(n):
                    raise ValueError("%s: another %s than the inputs before" % (name, p.symbol))
        return at

    def feed(self, arrays):
        """The graph's inputs for arrays of any size within the bounds. It counts on the zeros in the padding."""
        at, out = self.at(arrays), {}
        for name, axes in self.inputs.items():
            x = np.asarray(arrays[name])
            if not any(map(dynamic, axes)):
                out[name] = x
                continue
            out[name] = np.zeros([size(a) for a in axes], x.dtype)
            out[name][tuple(slice(n) for n in x.shape)] = x
        out.update((k, value_of(s, at)) for k, s in self.extra.items())
        return out

    def crop(self, name, y, at):
        """The valid part of the output `name`"""
        axes = self.outputs[name]
        y = np.asarray(y).reshape([size(a) for a in axes])
        for d, a in enumerate(axes):
            if dynamic(a):
                v = valid(a, at)
                n = int(v.sum())
                y = y[(slice(None),) * d + (slice(n) if v[:n].all() else v,)]
        return y

    def run(self, graph, arrays):
        """{output: array} of a compiled graph for arrays of any size within the bounds"""
        at, y = self.at(arrays), graph(self.feed(arrays))
        return {k: self.crop(k, y[k], at) for k in self.outputs}

    def natural(self, x):
        """The valid part of arrays that come at the bound, with the size of each symbol beside them under its name"""
        at = {s: v.index(int(np.asarray(x[s]).reshape(-1)[0])) for s, v in self.sizes.items() if s in x}
        at = {s: at.get(s, len(v) - 1) for s, v in self.sizes.items()}
        return {k: v[tuple(slice(int(valid(a, at).sum())) for a in self.inputs[k])] if k in self.inputs else v
                for k, v in x.items() if k not in self.sizes}

    def spread(self, name, y, at):
        """The reverse of `crop`, with NaN in the padding: a reference to compare whole outputs with."""
        axes = self.outputs[name]
        out = np.full([size(a) for a in axes], np.nan, np.float32)
        out[np.ix_(*(valid(a, at) for a in axes))] = y
        return out


UNARY = set("""Abs Acos Acosh Asin Asinh Atan Atanh Cast Ceil Celu Clip Cos Cosh Elu Erf Exp Floor Gelu HardSigmoid HardSwish
Identity IsInf IsNaN LeakyRelu Log Mish Neg Not Relu Round Selu Sigmoid Sign Sin Sinh Softplus Softsign Sqrt Tan Tanh
ThresholdedRelu""".split())
KEEP_ZERO = {"Abs", "Cast", "Ceil", "Erf", "Floor", "Gelu", "HardSwish", "Identity", "LeakyRelu", "Neg", "Relu", "Round",
             "Sign", "Sin", "Sqrt", "Tanh", "Softsign", "Mish", "Elu", "Selu"}
BROADCAST = set("""Add Sub Mul Div Pow Max Min Mod And Or Xor Equal Greater GreaterOrEqual Less LessOrEqual Where PRelu
BitShift""".split())
RULES = {}


def rule(*kinds):
    def put(f):
        RULES.update((k, f) for k in kinds)
        return f
    return put


class Pass:
    def __init__(self, model, opset, consts, probes):
        self.opset, self.consts, self.probes = opset, consts, probes  # probes: [(at, constants, shapes)]
        self.g, self.nodes, self.axes, self.zero, self.extra, self.inits = model.graph, [], {}, {}, {}, []
        self.types = {}
        self.cache, self.count, self.seen = {}, 0, set()

    def settled(self, n):
        """Refuse a constant that differs between sizes unless the rule of `n` has compared it (`constant`), or its effect is
        on the shape alone, which is compared for every node."""
        for k, i in enumerate(n.input):
            if i not in self.consts or i in self.seen or n.op_type in ("Slice", "Resize", "Reshape", "Expand") and k or (
                    n.op_type == "Gather" and k):
                continue
            for _, consts, _ in self.probes:
                if i not in consts or not np.array_equal(consts[i], self.consts[i], equal_nan=self.consts[i].dtype.kind == "f"):
                    raise Unsupported("the constant %s changes with the size" % i)

    def op(self, kind, *inputs, output=None, **attrs):
        ins = []
        for i in inputs:
            if not isinstance(i, str):
                self.count += 1
                self.inits.append(numpy_helper.from_array(np.asarray(i), "pad/const_%d" % self.count))
                i = self.inits[-1].name
            ins.append(i)
        self.count += 1
        output = output or "pad/%s_%d" % (kind, self.count)
        self.nodes.append(h.make_node(kind, ins, [output], **attrs))
        return output

    def host(self, *spec):
        """The input that the host fills by `spec`"""
        if spec not in self.cache:
            name = "pad/%s_%d" % (spec[0], len(self.extra))
            v = value_of(spec, {s: 0 for s in SymbolsOf(spec[1])})
            self.g.input.append(h.make_tensor_value_info(name, h.np_dtype_to_tensor_dtype(v.dtype), v.shape))
            self.cache[spec], self.extra[name] = name, spec
        return self.cache[spec]

    def shaped(self, x, axes, which):
        """The host's vector x per axis, as a factor of a tensor of `axes`"""
        return self.op("Reshape", x, np.int64([size(axes[which]) if d == which else 1 for d in range(len(axes))]))

    def mask(self, axes, which):
        """1 where every one of the axes `which` is valid, of the rank of `axes`"""
        key = (tuple(axes[d] if d in which else () for d in range(len(axes))),)
        if key not in self.cache:
            parts = [self.shaped(self.host("mask", axes[d]), axes, d) for d in which]
            for p in parts[1:]:
                parts[0] = self.op("Mul", parts[0], p)
            self.cache[key] = parts[0]
        return self.cache[key]

    def filled(self, x, which, value=0.0):
        """x with `value` in the padding of the axes `which`; zeros that are there already cost nothing"""
        axes = self.axes[x]
        which = [d for d in which if dynamic(axes[d]) and (value or axes[d] not in self.zero.get(x, ()))]
        if not which:
            return x
        if self.types.get(x, 1) not in (1, 10):
            raise Unsupported("padding inside %s, which is not float" % x)
        key = (x, tuple(which), value)
        if key not in self.cache:
            m = self.mask(axes, which)
            if not value:
                y = self.op("Mul", x, m)
            elif abs(value) == BIG:  # next to it the value does not count
                if (m, value) not in self.cache:
                    self.cache[m, value] = self.op("Mul", self.op("Sub", np.float32(1), m), np.float32(value))
                y = self.op("Add", x, self.cache[m, value])
            else:
                y = self.op("Add", self.op("Mul", x, m), self.op("Mul", self.op("Sub", np.float32(1), m), np.float32(value)))
            self.cache[key] = y
            self.axes[y], self.zero[y] = axes, self.zero.get(x, frozenset()) | (
                frozenset(axes[d] for d in which) if not value else frozenset())
        return self.cache[key]

    def row(self, x, d, k):
        """The k-th from the end of the valid ones along the axis d"""
        return self.op("Gather", x, self.host("at", self.axes[x][d], (k,)), axis=d)

    def edged(self, x, d):
        """x with its last valid row in the padding of the axis d"""
        axes = self.axes[x]
        y = self.op("Add", self.filled(x, [d]), self.op("Mul", self.row(x, d, -1), self.shaped(
            self.host("rest", axes[d]), axes, d)))
        self.axes[y] = axes
        return y

    def reflected(self, x, d, before, after):
        """x with `before` and `after` more rows on the axis d, which mirror those next to its ends"""
        axes, y = self.axes[x], self.filled(x, [d])
        shape = [size(a) for a in axes]
        n = before + shape[d] + after
        parts = [self.op("Gather", x, np.int64(range(before, 0, -1)), axis=d)] if before else []
        parts += [y] + ([np.zeros(shape[:d] + [after] + shape[d + 1:], np.float32)] if after else [])
        y = self.op("Concat", *parts, axis=d) if len(parts) > 1 else y
        for k in range(after):  # one by one: with one Gather of all rows DenseNet-Blur takes 79 ms, not 20
            hot = self.op("Reshape", self.host("hot", axes[d], k, before, n), np.int64([n if i == d else 1 for i in range(len(axes))]))
            y = self.op("Add", y, self.op("Mul", self.row(x, d, -2 - k), hot))
        return y

    def least(self, x):
        """What a maximum over x takes for its padding: 0 where x has nothing below it"""
        def positive(x, depth=8):
            by = next((n for n in self.nodes[::-1] if x in n.output), None)
            if by is None or not depth:
                return x in self.consts and self.consts[x].min() >= 0 or self.extra.get(x, "?")[0] == "mask"
            if by.op_type in ("Relu", "Sigmoid", "Softmax", "Abs", "HardSigmoid"):
                return True
            reads = by.input[:1] if by.op_type in ("MaxPool", "Transpose", "Reshape", "Identity") else by.input
            return by.op_type in ("MaxPool", "Transpose", "Reshape", "Identity", "Mul", "Add", "Concat") and all(
                positive(i, depth - 1) for i in reads)
        return 0.0 if positive(x) else -BIG

    def masked(self, by, bias):
        """The scores of attention with `bias` in the mask that the model adds to them already, once for all its layers"""
        if by is None or by.op_type != "Add":
            return None
        volume = {i: self.consts[i].size if i in self.consts else math.prod(map(size, self.axes[i])) for i in by.input}
        mask = min(volume, key=volume.get)
        axes = [canonical((s,)) for s in self.consts[mask].shape] if mask in self.consts else self.axes[mask]
        host, x, d = bias
        if len(volume) < 2 or volume[mask] == max(volume.values()) or len(axes) != len(x) or size(axes[d]) != size(x[d]):
            return None
        key = (mask, host)
        if key not in self.cache:
            self.cache[key] = self.op("Add", mask, self.shaped(host, x, d))
        return self.op("Add", next(i for i in by.input if i != mask), self.cache[key])

    def constant(self, name, axes):
        """`axes` for a constant that meets them: what the probes have has to be its valid part"""
        c = self.consts[name]
        self.seen.add(name)
        axes = [a if n > 1 and size(a) == n else canonical((n,)) for a, n in zip(axes, c.shape)]
        for at, consts, _ in self.probes:
            p = consts.get(name)
            # an axis that does not grow with the bound is one that only happens to have its size
            if p is not None and p.ndim == c.ndim:
                axes = [canonical((n,)) if n == m and dynamic(a) and valid(a, at).sum() != m else a
                        for a, n, m in zip(axes, c.shape, p.shape)]
        for at, consts, _ in self.probes:
            p = consts.get(name)
            v = c[np.ix_(*(valid(a, at) for a in axes))] if c.ndim else c
            if p is None or p.shape != v.shape or not np.allclose(p, v, 1e-5, 1e-6, equal_nan=True):
                raise Unsupported("the constant %s changes with the size, by more than its extent" % name)
        return axes

    def of(self, name, like=None):
        if name in self.consts:
            return self.constant(name, like or [()] * self.consts[name].ndim)
        return self.axes[name]


def SymbolsOf(axis):
    for f in axis:
        if isinstance(f, Prefix):
            yield f.symbol
        elif isinstance(f, Joined):
            for a in f.axes:
                yield from SymbolsOf(a)


def positive(axis, rank):
    return axis + rank if axis < 0 else axis


def broadcast(p, names):
    """(the axes of the result, the axes of each input aligned to them)"""
    rank = max(len(p.consts[n].shape) if n in p.consts else len(p.axes[n]) for n in names)
    out = [()] * rank
    for n in names:
        if n not in p.consts:
            for d, a in enumerate([()] * (rank - len(p.axes[n])) + list(p.axes[n])):
                if not out[d] or dynamic(a) and not dynamic(out[d]):
                    out[d] = a
    for n in names:
        if n in p.consts:
            r = p.consts[n].ndim
            for d, a in enumerate(p.constant(n, out[rank - r:]), rank - r):
                out[d] = out[d] or a
    return out


@rule(*UNARY)
def unary(p, n, a):
    p.zero[n.output[0]] = p.zero.get(n.input[0], frozenset()) if n.op_type in KEEP_ZERO else frozenset()
    return n, [p.axes[n.input[0]]]


@rule(*BROADCAST)
def elementwise(p, n, a):
    names = [i for i in n.input if i]
    axes = broadcast(p, names)
    zeros = [p.zero.get(i, frozenset()) for i in names]
    p.zero[n.output[0]] = (frozenset().union(*zeros) if n.op_type in ("Mul", "And") else zeros[0] if n.op_type == "Div" else
                           frozenset.intersection(*zeros) if n.op_type in ("Add", "Sub", "Max", "Min") else frozenset())
    return n, [axes]


@rule("QuantizeLinear", "DequantizeLinear")
def scaled(p, n, a):
    if any(p.consts[i].size > 1 and dynamic(p.axes[n.input[0]][a.get("axis", 1)]) for i in n.input[1:] if i):
        raise Unsupported("a scale for each step of a padded axis")
    p.types[n.output[0]] = 1 if n.op_type[0] == "D" else 2
    p.zero[n.output[0]] = p.zero.get(n.input[0], frozenset())
    return n, [p.axes[n.input[0]]]


@rule("Transpose")
def transpose(p, n, a):
    x = p.axes[n.input[0]]
    p.zero[n.output[0]] = p.zero.get(n.input[0], frozenset())
    return n, [[x[d] for d in a.get("perm", range(len(x))[::-1])]]


@rule("Reshape", "Flatten", "Squeeze", "Unsqueeze")
def reshape(p, n, a):
    x, shape = p.axes[n.input[0]], p.shapes[n.output[0]]
    out = regroup(x, shape)
    p.zero[n.output[0]] = frozenset(z for z in p.zero.get(n.input[0], ()) if z in out)
    return n, [out]


@rule("Expand")
def expand(p, n, a):
    shape = p.shapes[n.output[0]]
    x = [()] * (len(shape) - len(p.axes[n.input[0]])) + list(p.axes[n.input[0]])
    axes = [i or canonical((s,)) for i, s in zip(x, shape)]
    for d, (i, s) in enumerate(zip(x, shape)):  # grown to a padded size: the probes know, and the input that has it
        if not i and s > 1 and any(shapes[n.output[0]][d] != s for _, _, shapes in p.probes):
            axes[d] = next((c for c in p.known if size(c) == s and all(
                valid(c, at).sum() == shapes[n.output[0]][d] for at, _, shapes in p.probes)), None)
            if axes[d] is None:
                raise Unsupported("Expand to a size no input has")
    return n, [axes]


@rule("MatMul")
def matmul(p, n, a):
    rank = [p.consts[i].ndim if i in p.consts else len(p.axes[i]) for i in n.input]
    if min(rank) < 2:
        raise Unsupported("MatMul of a vector")
    pair = [None if i in p.consts else p.axes[i] for i in n.input]
    inner = pair[0][-1] if pair[0] else pair[1][-2]
    x, y = (p.of(i, None if q else [()] * (r - 2) + ([(), inner] if k == 0 else [inner, ()]))
            for k, (i, q, r) in enumerate(zip(n.input, pair, rank)))
    if dynamic(x[-1]) or dynamic(y[-2]):
        clean = [x[-1] in p.zero.get(n.input[0], ()), y[-2] in p.zero.get(n.input[1], ())]
        if not any(clean):
            k = 0 if pair[0] else 1
            n.input[k] = p.filled(n.input[k], [len(pair[k]) - (1 if k == 0 else 2)])
    top = max(rank) - 2
    x, y = [()] * (top + 2 - len(x)) + list(x), [()] * (top + 2 - len(y)) + list(y)
    keep = set(p.zero.get(n.input[0], ())) & {x[-2]} | set(p.zero.get(n.input[1], ())) & {y[-1]}
    p.zero[n.output[0]] = frozenset(keep)
    return n, [[i if dynamic(i) else j or i for i, j in zip(x[:-2], y[:-2])] + [x[-2], y[-1]]]


@rule("Gemm")
def gemm(p, n, a):
    x, w = p.axes[n.input[0]], p.consts.get(n.input[1])
    if w is None or dynamic(x[1]) or a.get("transA") or len(n.input) > 2 and p.consts[n.input[2]].ndim > 1:
        raise Unsupported("Gemm along a padded axis")
    return n, [[x[0], canonical((w.shape[0 if a.get("transB") else 1],))]]


@rule("Softmax", "LogSoftmax")
def softmax(p, n, a):
    x = p.axes[n.input[0]]
    d = positive(a.get("axis", -1), len(x))
    if dynamic(x[d]):
        scores, bias = n.input[0], (p.host("bias", x[d]), x, d)
        by = next((m for m in p.nodes[::-1] if scores in m.output), None)
        n.input[0] = p.masked(by, bias) or p.op("Add", scores, p.shaped(*bias))
        p.zero[n.output[0]] = frozenset([x[d]] if n.op_type == "Softmax" else [])
    return n, [x]


FILL = {"ReduceSum": 0, "ReduceMean": 0, "ReduceL1": 0, "ReduceL2": 0, "ReduceSumSquare": 0, "ReduceMax": -BIG,
        "ReduceMin": BIG, "ReduceProd": 1, "GlobalAveragePool": 0, "GlobalMaxPool": -BIG}


@rule(*FILL)
def reduce(p, n, a):
    x = p.axes[n.input[0]]
    if n.op_type.startswith("Global"):
        over, keep = range(2, len(x)), 1
    else:
        over = p.consts[n.input[1]].tolist() if len(n.input) > 1 and n.input[1] else a.get("axes")
        if over is None:
            over = () if a.get("noop_with_empty_axes") else range(len(x))
        over, keep = [positive(d, len(x)) for d in over], a.get("keepdims", 1)
    out = [() if d in over else i for d, i in enumerate(x) if keep or d not in over]
    pads = [d for d in over if dynamic(x[d])]
    if pads:
        n.input[0] = p.filled(n.input[0], pads, p.least(n.input[0]) if FILL[n.op_type] == -BIG else FILL[n.op_type])
        if n.op_type in ("ReduceMean", "GlobalAveragePool"):
            result, n.output[0] = n.output[0], n.output[0] + "/padded"
            for k, d in enumerate(pads):
                y = result if k == len(pads) - 1 else "%s/padded_%d" % (result, k)
                p.late.append(("Mul", (p.late[-1][2] if k else n.output[0], p.host("size", x[d])), y))
    return n, [out]


def windows(p, n, a, kernel, spatial):
    """The spatial axes behind a window operator, and its attributes checked"""
    r = len(kernel)
    stride, dil = a.get("strides", [1] * r), a.get("dilations", [1] * r)
    pads, auto = list(a.get("pads", [0] * 2 * r)), a.get("auto_pad", b"NOTSET").decode()
    shape, out = p.shapes[n.output[0]], []
    for d, axis in enumerate(spatial):
        reach = dil[d] * (kernel[d] - 1) + 1
        if not dynamic(axis):
            out.append(canonical((shape[2 + d],)))
            continue
        if len(axis) != 1 or not isinstance(axis[0], Prefix):
            raise Unsupported("%s over joined axes" % n.op_type)
        q = axis[0]
        if auto.startswith("SAME"):
            need = {max((math.ceil(m / stride[d]) - 1) * stride[d] + reach - m, 0) for m in q.lengths[1:]}
            if len(need) > 1:
                raise Unsupported("%s with auto_pad, whose padding changes with the size: use sizes in steps of %d" % (
                    n.op_type, stride[d]))
            total = need.pop()
            pads[d], pads[d + r] = (total // 2, total - total // 2) if auto == "SAME_UPPER" else (total - total // 2, total // 2)
        rounding = math.ceil if a.get("ceil_mode") else math.floor

        def count(m):
            v = rounding((m + pads[d] + pads[d + r] - reach) / stride[d]) + 1
            if a.get("ceil_mode") and (v - 1) * stride[d] >= m + pads[d]:
                v -= 1
            return max(v, 0)
        out.append((Prefix(q.symbol, tuple(count(m) for m in q.lengths), shape[2 + d]),))
    return out


@rule("Conv")
def conv(p, n, a):
    x, w = p.axes[n.input[0]], p.consts.get(n.input[1])
    if dynamic(x[1]) or w is None and any(map(dynamic, p.axes[n.input[1]])):
        raise Unsupported("a convolution whose channels are padded")
    kernel = (w.shape if w is not None else p.shapes[n.input[1]])[2:]
    out = windows(p, n, a, kernel, x[2:])
    n.input[0] = p.filled(n.input[0], [2 + d for d, k in enumerate(kernel) if k > 1])
    return n, [[x[0], canonical((p.shapes[n.output[0]][1],))] + out]


@rule("ConvTranspose")
def deconvolution(p, n, a):
    x, kernel, r = p.axes[n.input[0]], p.shapes[n.input[1]][2:], len(p.axes[n.input[0]]) - 2
    stride, dil, pads = a.get("strides", [1] * r), a.get("dilations", [1] * r), a.get("pads", [0] * 2 * r)
    extra, out = a.get("output_padding", [0] * r), []
    if any(map(dynamic, x[2:])) and (a.get("auto_pad", b"NOTSET") != b"NOTSET" or "output_shape" in a) or dynamic(x[1]):
        raise Unsupported("ConvTranspose with a given output size")
    for d, axis in enumerate(x[2:]):
        if dynamic(axis) and (len(axis) > 1 or not isinstance(axis[0], Prefix)):
            raise Unsupported("ConvTranspose over joined axes")
        out.append((Prefix(axis[0].symbol, tuple(max((m - 1) * stride[d] + dil[d] * (kernel[d] - 1) + 1 + extra[d] - pads[d] - pads[
            d + r], 0) for m in axis[0].lengths), p.shapes[n.output[0]][2 + d]),) if dynamic(axis) else canonical(
                (p.shapes[n.output[0]][2 + d],)))
    n.input[0] = p.filled(n.input[0], range(2, 2 + r))
    return n, [[x[0], canonical((p.shapes[n.output[0]][1],))] + out]


@rule("MaxPool", "AveragePool")
def pool(p, n, a):
    x = p.axes[n.input[0]]
    if len(n.output) > 1:
        raise Unsupported("the indices of MaxPool")
    out = [x[:2] + windows(p, n, a, a["kernel_shape"], x[2:])]
    pads = [d for d in range(2, len(x)) if dynamic(x[d]) and a["kernel_shape"][d - 2] > 1]
    if not pads:
        return n, out
    if n.op_type == "MaxPool":
        fill = p.least(n.input[0])
        n.input[0] = p.filled(n.input[0], pads, fill)
        if fill:  # not to stay: a layer that only scales it would make it overflow
            result, n.output[0] = n.output[0], n.output[0] + "/padded"
            p.late.append(("Mul", (n.output[0], p.mask(out[0], pads)), result))
            p.zero[result] = frozenset(out[0][d] for d in pads)
        return n, out
    ceil = a.get("ceil_mode") and any(
        (m - k) % s for d, k, s in zip(range(2, len(x)), a["kernel_shape"], a.get("strides", [1] * (len(x) - 2)))
        for m in (x[d][0].lengths[1:] if dynamic(x[d]) else [size(x[d])]))
    grows = any(a.get("pads", [])) or ceil or a.get("auto_pad", b"NOTSET") not in (b"NOTSET", b"VALID")
    m = p.mask(x, pads)
    n.input[0] = p.filled(n.input[0], pads)
    if not grows:
        return n, out
    if ceil and a.get("count_include_pad"):
        raise Unsupported("AveragePool with ceil_mode and count_include_pad")
    if not a.get("count_include_pad"):  # the mean of the valid ones: over the share of them
        result, n.output[0] = n.output[0], n.output[0] + "/padded"
        whole = p.op("Expand", m, np.int64([1, 1] + [size(i) for i in x[2:]]))
        share = p.op("AveragePool", whole, **{k: v for k, v in a.items()})
        p.late.append(("Div", (n.output[0], p.op("Max", share, np.float32(1e-3))), result))
    return n, out


@rule("Concat")
def concat(p, n, a):
    d = None
    known = [p.axes[i] for i in n.input if i not in p.consts]
    d = positive(a["axis"], len(known[0]))
    like = [next((x[k] for x in known if dynamic(x[k])), known[0][k]) for k in range(len(known[0]))]
    every = []
    for i in n.input:
        every.append(p.constant(i, like[:d] + [()] + like[d + 1:]) if i in p.consts else p.axes[i])
    parts = [x[d] for x in every]
    like[d] = (Joined(tuple(parts)),) if any(map(dynamic, parts)) else canonical((sum(map(size, parts)),))
    p.zero[n.output[0]] = frozenset.intersection(*(p.zero.get(i, frozenset()) for i in n.input)) - {like[d]}
    return n, [like]


@rule("Split")
def split(p, n, a):
    x = p.axes[n.input[0]]
    d = positive(a.get("axis", 0), len(x))
    if dynamic(x[d]):
        parts = x[d][0].axes if isinstance(x[d][0], Joined) and len(x[d]) == 1 else ()
        if [size(i) for i in parts] != [p.shapes[o][d] for o in n.output]:
            raise Unsupported("Split of a padded axis")
    else:
        parts = [canonical((p.shapes[o][d],)) for o in n.output]
    return n, [x[:d] + [i] + x[d + 1:] for i in parts]


@rule("BatchNormalization", "LRN")
def batch_norm(p, n, a):
    if dynamic(p.axes[n.input[0]][1]):
        raise Unsupported("%s of padded channels" % n.op_type)
    return n, [p.axes[n.input[0]]]


def taken(p, n, d, positions):
    """n replaced by the Gather of `positions` (a host input or constant) along the axis d"""
    return h.make_node("Gather", [n.input[0], positions], [n.output[0]], axis=d)


@rule("Slice")
def slicing(p, n, a):
    if len(n.input) < 3:
        raise Unsupported("Slice before opset 10")
    x = list(p.axes[n.input[0]])
    names = list(n.input[1:]) + [""] * (5 - len(n.input))

    def values(consts, k, default):
        return consts[names[k]].tolist() if names[k] else default
    start = values(p.consts, 0, None)
    axes, step = values(p.consts, 2, list(range(len(start)))), values(p.consts, 3, [1] * len(start))
    for k, d in enumerate(axes):
        d = positive(d, len(x))
        have, get = size(x[d]), p.shapes[n.output[0]][d]
        if not dynamic(x[d]):
            for at, consts, _ in p.probes:
                if values(consts, 0, None)[k] != start[k]:
                    raise Unsupported("Slice from a position that depends on the size")
            grows = [shapes[n.output[0]][d] for _, _, shapes in p.probes]
            if any(m != get for m in grows):  # the first n of a longer table
                found = next((c for c in p.known if size(c) == get and [valid(c, at).sum() for at, _, _ in p.probes] == grows),
                             None)
                if found is None:
                    raise Unsupported("Slice to a size no input has")
                x[d] = found
            else:
                x[d] = canonical((get,))
            continue
        if get == have and step[k] == 1:
            continue
        if step[k] != 1:
            raise Unsupported("Slice with a step along a padded axis")
        starts = [values(c, 0, None)[k] for _, c, _ in p.probes]
        lengths = [int(valid(x[d], at).sum()) for at, _, _ in p.probes]
        gets = [shapes[n.output[0]][d] for _, _, shapes in p.probes]
        if all(m == get for m in gets):  # a fixed number of steps: from the end or from the start
            i, js = start[k] if start[k] < 0 else start[k] - have, [s if s < 0 else s - m for s, m in zip(starts, lengths)]
            if any(j != i for j in js):
                i = start[k]
                if i < 0 or any(s != i for s in starts):
                    raise Unsupported("Slice from a position that depends on the size")
            if len(axes) > 1:
                raise Unsupported("Slice of several axes, one of them padded")
            p.zero[n.output[0]] = frozenset()
            where = p.host("at", x[d], tuple(range(i, i + get)))
            x[d] = canonical((get,))
            return taken(p, n, d, where), [x]
        q = x[d][0]
        lead = start[k] + have if start[k] < 0 else start[k]
        if any((s + m if s < 0 else min(s, m)) != valid(x[d], at)[:lead].sum() for s, m, (at, _, _) in zip(
                starts, lengths, p.probes)):
            raise Unsupported("Slice from a position that depends on the size")
        if isinstance(q, Joined) and len(x[d]) == 1:  # one side of what a Concat joined
            edges = np.cumsum([0] + [size(i) for i in q.axes])
            if lead in edges and lead + get in edges:
                inner = q.axes[list(edges).index(lead):list(edges).index(lead + get)]
                x[d] = inner[0] if len(inner) == 1 else (Joined(inner),)
                continue
        cut = have - lead - get
        if len(x[d]) == 1 and isinstance(q, Prefix) and all(m - lead - cut == g for m, g in zip(lengths, gets)):
            x[d] = (Prefix(q.symbol, tuple(max(m - lead - cut, 0) for m in q.lengths), get),)
            continue
        raise Unsupported("Slice of a padded axis")
    p.zero[n.output[0]] = frozenset()
    return n, [x]


@rule("Gather")
def gather(p, n, a):
    if n.input[0] in p.consts:
        x = [canonical((s,)) for s in p.consts[n.input[0]].shape]
        p.constant(n.input[0], x)
    else:
        x = p.axes[n.input[0]]
    d = positive(a.get("axis", 0), len(x))
    if n.input[1] in p.consts:
        i = p.consts[n.input[1]]
        if dynamic(x[d]):
            lengths = [int(valid(x[d], at).sum()) for at, _, _ in p.probes]
            theirs = [c[n.input[1]] for _, c, _ in p.probes]
            end = np.where(i < 0, i, i - size(x[d]))  # counted from the end
            if all(np.array_equal(np.where(t < 0, t, t - m), end) for t, m in zip(theirs, lengths)):
                i = end
            elif not all(np.array_equal(t, i) for t in theirs):
                raise Unsupported("Gather at positions that depend on the size")
            where = p.host("at", x[d], tuple(int(v) for v in i.reshape(-1)))
            n.input[1] = where if i.ndim == 1 else p.op("Reshape", where, np.int64(i.shape))
            index = [canonical((s,)) for s in i.shape]
        else:
            like = [next((c for c in p.known if size(c) == s and all(valid(c, at).sum() == t[n.input[1]].shape[k]
                                                                    for at, t, _ in p.probes)), ()) for k, s in enumerate(i.shape)]
            index = p.constant(n.input[1], like)
    else:
        if dynamic(x[d]):
            raise Unsupported("Gather along a padded axis by computed positions")
        index = p.axes[n.input[1]]
    return n, [list(x[:d]) + list(index) + list(x[d + 1:])]


@rule("Resize")
def resize(p, n, a):
    x, shape = p.axes[n.input[0]], p.shapes[n.output[0]]
    nearest, out = a.get("mode", b"nearest") == b"nearest", []
    for d, axis in enumerate(x):
        if not dynamic(axis):
            out.append(canonical((shape[d],)))
            continue
        have = size(axis)
        if shape[d] == have:
            out.append(axis)
            continue
        q = axis[0]
        if len(axis) > 1 or not isinstance(q, Prefix) or any(m * shape[d] % have for m in q.lengths) or a.get(
                "coordinate_transformation_mode", b"half_pixel") not in (b"half_pixel", b"asymmetric", b"pytorch_half_pixel"):
            raise Unsupported("Resize of a padded axis from %d to %d" % (have, shape[d]))
        out.append((Prefix(q.symbol, tuple(m * shape[d] // have for m in q.lengths), shape[d]),))
        if not nearest or shape[d] % have:
            n.input[0] = p.edged(n.input[0], d)
    return n, [out]


@rule("Pad")
def pad(p, n, a):
    x, amounts = p.axes[n.input[0]], p.consts[n.input[1]].tolist() if len(n.input) > 1 else a["pads"]
    r, out = len(x), []
    if len(n.input) > 3 and n.input[3]:
        raise Unsupported("Pad with axes")
    fill = float(p.consts[n.input[2]].reshape(-1)[0]) if len(n.input) > 2 and n.input[2] else a.get("value", 0.0)
    where = [d for d in range(r) if dynamic(x[d]) and (amounts[d] or amounts[d + r])]
    for d, axis in enumerate(x):
        if d not in where:
            out.append(axis if dynamic(axis) else canonical((p.shapes[n.output[0]][d],)))
            continue
        q = axis[0]
        mode = a.get("mode", b"constant").decode()
        if len(axis) > 1 or not isinstance(q, Prefix) or min(amounts[d], amounts[d + r]) < 0 and mode != "constant":
            raise Unsupported("Pad of a padded axis with %s" % mode)
        out.append((Prefix(q.symbol, tuple(m + amounts[d] + amounts[d + r] for m in q.lengths), p.shapes[n.output[0]][d]),))
        if mode == "edge":
            n.input[0] = p.edged(n.input[0], d)
        elif mode == "wrap":
            raise Unsupported("Pad of a padded axis with wrap")
        elif mode == "reflect":
            turned = p.reflected(n.input[0], d, amounts[d], amounts[d + r])
            x = list(x)
            x[d], p.axes[turned], n.input[0], amounts[d], amounts[d + r] = out[d], x, turned, 0, 0
    if where and a.get("mode", b"constant") not in (b"constant", b"edge"):
        if not any(amounts):
            n = h.make_node("Identity", n.input[:1], n.output)
        elif len(n.input) > 1:
            p.inits.append(numpy_helper.from_array(np.int64(amounts), n.output[0] + "/pads"))
            n.input[1] = p.inits[-1].name
        else:
            raise Unsupported("Pad before opset 11")
    elif where and a.get("mode", b"constant") == b"constant":
        n.input[0] = p.filled(n.input[0], where, fill)
    return n, [out]


@rule("InstanceNormalization")
def instance_norm(p, n, a):
    x = p.axes[n.input[0]]
    over = range(2, len(x))
    if any(dynamic(x[d]) for d in over):  # by its definition, over the valid ones
        pads, y = [d for d in over if dynamic(x[d])], n.input[0]
        shape, ax = np.int64([1, -1] + [1] * len(over)), list(over)

        def mean(v):
            m = (p.op("ReduceMean", v, np.int64(ax), keepdims=1) if p.opset >= 18 else
                 p.op("ReduceMean", v, axes=ax, keepdims=1))
            for d in pads:
                m = p.op("Mul", m, p.host("size", x[d]))
            return m
        c = p.op("Sub", y, mean(p.filled(y, pads)))
        p.axes[c] = x
        c = p.filled(c, pads)
        # squared over the 64th of its largest value, for fp16 (see lower.contrib_norm)
        top = p.op("Abs", c)
        top = p.op("ReduceMax", top, np.int64(ax), keepdims=1) if p.opset >= 18 else p.op("ReduceMax", top, axes=ax, keepdims=1)
        top = p.op("Max", p.op("Mul", top, np.float32(1 / 64)), np.float32(1e-3))
        small, eps = p.op("Div", c, top), p.op("Div", np.float32(a.get("epsilon", 1e-5) ** 0.5), top)
        std = p.op("Sqrt", p.op("Add", mean(p.op("Mul", small, small)), p.op("Mul", eps, eps)))
        s, b = (p.op("Reshape", i, shape) for i in n.input[1:3])
        n = h.make_node("Add", [p.op("Mul", p.op("Div", small, std), s), b], [n.output[0]])
    return n, [x]


@rule("LayerNormalization")
def layer_norm(p, n, a):
    x = p.axes[n.input[0]]
    if any(dynamic(i) for i in x[positive(a.get("axis", -1), len(x)):]) or len([o for o in n.output if o]) > 1:
        raise Unsupported("LayerNormalization over a padded axis")
    return n, [x]


@rule("ArgMax", "ArgMin")
def arg(p, n, a):
    x = p.axes[n.input[0]]
    d = positive(a.get("axis", 0), len(x))
    if dynamic(x[d]):
        if len(x[d]) > 1 or not isinstance(x[d][0], Prefix):
            raise Unsupported("%s over joined axes" % n.op_type)
        n.input[0] = p.filled(n.input[0], [d], -BIG if n.op_type == "ArgMax" else BIG)
    return n, [[() if k == d else i for k, i in enumerate(x) if k != d or a.get("keepdims", 1)]]


@rule("CumSum")
def cumsum(p, n, a):
    if a.get("reverse") and dynamic(p.axes[n.input[0]][int(p.consts[n.input[1]].reshape(-1)[0])]):
        raise Unsupported("CumSum from the end of a padded axis")
    return n, [p.axes[n.input[0]]]


@rule("LSTM", "GRU")
def recurrent(p, n, a):
    x = p.axes[n.input[0]]
    if a.get("direction", b"forward") != b"forward" or a.get("layout"):
        raise Unsupported("%s that reads the padding first" % n.op_type)
    hidden = canonical((a["hidden_size"],))
    out = [[x[0], (), x[1], hidden], [(), x[1], hidden], [(), x[1], hidden]][:len(n.output)]
    if dynamic(x[0]) and any(n.output[1:]):
        if len(n.output) > 2 and n.output[2]:
            raise Unsupported("the last cell state of an LSTM over a padded axis")
        y, last = n.output[0] or n.output[1] + "/all", n.output[1]
        n.output[0], n.output[1] = y, ""
        end = p.host("at", x[0], (-1,))
        p.late.append(("Gather", (y, end), last + "/end", dict(axis=0)))
        p.late.append(("Reshape", (last + "/end", np.int64(p.shapes[last])), last))
    return n, out


def grown(model, bounds):
    """`bounds` {symbol: N or (N, step)} as {symbol: its sizes, 0 first}"""
    symbols = {d.dim_param for i in model.graph.input for d in i.type.tensor_type.shape.dim if d.dim_param}
    if set(bounds) - symbols:
        raise ValueError("no input has the dimension %s; there are %s" % (
            ", ".join(sorted(set(bounds) - symbols)), ", ".join(sorted(symbols)) or "none"))
    out = {}
    for s, b in bounds.items():
        n, step = b if isinstance(b, (tuple, list)) else (b, 1)
        if n % step:
            raise ValueError("%s: %d is no multiple of %d" % (s, n, step))
        out[s] = tuple(range(0, n + 1, step))
    return out


def named(model, shapes):
    """The model with the inputs' shapes given in `shapes` {input: [3, "height", ...]}"""
    if shapes:
        model = onnx.ModelProto.FromString(model.SerializeToString())
        for i in model.graph.input:
            if i.name in shapes:
                i.type.CopyFrom(h.make_tensor_type_proto(i.type.tensor_type.elem_type, shapes[i.name]))
        del model.graph.value_info[:]
        for o in model.graph.output:
            o.type.tensor_type.ClearField("shape")
    return model


def shapes_of(model, consts):
    g = onnx.shape_inference.infer_shapes(lower.outline(model), data_prop=True).graph
    every = list(g.input) + list(g.value_info) + list(g.output)
    shapes = {v.name: [d.dim_value for d in v.type.tensor_type.shape.dim] for v in every}
    shapes.update((k, list(v.shape)) for k, v in consts.items())
    return shapes, {v.name: v.type.tensor_type.elem_type for v in every}


def padded(model, bounds, dims=None):
    """The model for every size of the symbolic dimensions `bounds` {name: N, or (N, step) for the multiples of step up to
    N}; `dims` gives the others a value (as for ov_ir.simplify), or an input a shape of numbers and names."""
    dims = dict(dims or {})
    given = {k: v for k, v in dims.items() if isinstance(v, (list, tuple))}
    model = named(model, given)
    dims = {k: v for k, v in dims.items() if k not in given}
    sizes = grown(model, bounds)
    symbols = {i.name: [d.dim_param if d.dim_param in sizes else None for d in i.type.tensor_type.shape.dim]
               for i in model.graph.input}

    def folded(at):
        m = ov_ir.simplify(model, {**dims, **{s: sizes[s][i] for s, i in at.items()}})
        consts = {i.name: numpy_helper.to_array(i) for i in m.graph.initializer}
        return m, consts, *shapes_of(m, consts)
    full, consts, shapes, types = folded({s: len(v) - 1 for s, v in sizes.items()})
    probes = []
    for k, part in enumerate((0.7, 0.45)):  # every symbol at a size of its own
        at = {s: min(max(math.ceil((len(v) - 1) * part) - (j if k else 0), 1), len(v) - 1) for j, (s, v) in enumerate(
            sorted(sizes.items()))}
        m, c, sh, _ = folded(at)
        if [(n.op_type, n.input, n.output) for n in m.graph.node] != [(n.op_type, n.input, n.output) for n in full.graph.node]:
            raise Unsupported("other operators at other sizes")
        probes.append((at, c, sh))
    opset = next(o.version for o in full.opset_import if o.domain in ("", "ai.onnx"))
    out = onnx.ModelProto.FromString(full.SerializeToString())
    p = Pass(out, opset, consts, probes)
    p.shapes, p.types, p.late = shapes, types, []
    for i in full.graph.input:
        if i.name not in consts:
            p.axes[i.name] = [(Prefix(s, sizes[s], n),) if s else canonical((n,)) for s, n in zip(
                symbols[i.name], shapes[i.name])]
            p.zero[i.name] = frozenset(filter(dynamic, p.axes[i.name]))  # as `feed` has it
    inputs = dict(p.axes)
    p.known = list(dict.fromkeys(a for x in inputs.values() for a in x if dynamic(a)))
    for node in full.graph.node:
        n = onnx.NodeProto.FromString(node.SerializeToString())
        a = ov_ir.attrs_of(n)
        names = [i for i in n.input if i and i not in consts]
        lost = [o for sh in [shapes] + [sh for _, _, sh in probes] for o in node.output if o and 0 > min(sh.get(o, [-1]) or [0])]
        if lost:
            raise Unsupported("%s (%s): no shape at some size: the file is for one size of the input, or its data decides" % (
                node.op_type, lost[0]))
        moving = any(dynamic(d) for i in names for d in p.axes[i])
        try:
            if n.op_type in RULES and (moving or any(sh[o] != shapes[o] for _, _, sh in probes for o in n.output if o)):
                n, axes = RULES[n.op_type](p, n, a)
            elif moving:
                raise Unsupported("no rule for this operator")
            else:
                axes = [[canonical((s,)) for s in shapes[o]] for o in n.output if o]
            p.settled(node)
        except Unsupported as e:
            raise Unsupported("%s (%s): %s" % (node.op_type, node.output[0], e)) from None
        p.nodes.append(n)
        for kind, ins, result, *attrs in p.late:
            p.op(kind, *ins, output=result, **(attrs[0] if attrs else {}))
        p.late = []
        for o, x in zip([o for o in node.output if o] if len(axes) != len(node.output) else node.output, axes):
            if not o:
                continue
            p.axes[o] = x = [tuple(i) for i in x]
            for at, sh in [({s: len(v) - 1 for s, v in sizes.items()}, shapes)] + [(at, sh) for at, _, sh in probes]:
                if [int(valid(i, at).sum()) for i in x] != sh[o]:
                    raise Unsupported("%s (%s): its shape is %s, and by the rules %s" % (node.op_type, o, sh[o], [
                        int(valid(i, at).sum()) for i in x]))
            for i in x:
                if dynamic(i) and i not in p.known:
                    p.known.append(i)
    del out.graph.node[:]
    out.graph.node.extend(lower.alive(p.nodes, {o.name for o in out.graph.output}))
    out.graph.initializer.extend(p.inits)
    del out.graph.value_info[:]
    for o in out.graph.output:
        o.type.CopyFrom(h.make_tensor_type_proto(types[o.name], shapes[o.name]))
    have = {i.name for i in list(out.graph.input) + list(out.graph.initializer)} | {""}
    for n in out.graph.node:
        assert have.issuperset(n.input), "%s reads what is written later" % n.output[0]
        have.update(n.output)
    return Padded(out, inputs, {o.name: p.axes[o.name] for o in full.graph.output}, p.extra, sizes)
