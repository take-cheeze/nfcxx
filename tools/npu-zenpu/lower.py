"""ONNX operators written as simpler ones, for those that neither the IR nor the driver has (or has wrong): `ov_ir.simplify`
runs this until nothing is left to do, so a rule may use what another one lowers.

- An operator that the ONNX standard defines as a function (Selu, GroupNormalization, Attention, ...: 30 or so) is expanded
  from that definition.
- `RULES` has the rest: `rule(c, n, a)` gets the node and its attributes, writes nodes through `c` and returns the names that
  take the outputs' place.
- If, Loop and Scan become plain nodes where the constants decide how they run.
"""
import math

import numpy as np
import onnx
import onnx.shape_inference
import onnx.version_converter
from onnx import helper as h
from onnx import numpy_helper


class Later(Exception):
    """A shape or constant the rule needs is not known (yet)."""


class Context:
    def __init__(self, node, opset, shapes, types, consts, producer):
        self.node, self.opset, self.shapes, self.types, self.consts = node, opset, shapes, types, consts
        self.producer = producer
        self.nodes, self.new, self.count = [], {}, 0

    def name(self, hint):
        self.count += 1
        base = next(o for o in self.node.output if o)
        return "%s/%s_%d" % (base, hint, self.count)

    def op(self, kind, *inputs, outputs=1, **attrs):
        """Write a node; arrays and numbers among the inputs become constants."""
        ins = [i if isinstance(i, str) else self.const(i) for i in inputs]
        outs = [self.name(kind) for _ in range(outputs)]
        self.nodes.append(h.make_node(kind, ins, outs, **attrs))
        return outs[0] if outputs == 1 else outs

    def const(self, a):
        name = self.name("const")
        self.new[name] = np.asarray(a)
        return name

    def shape(self, name):
        s = self.shapes.get(name)
        if s is None or -1 in s:
            raise Later("the shape of %s" % name)
        return list(s)

    def value(self, name):
        if name not in self.consts:
            raise Later("the value of %s" % name)
        return self.consts[name]

    def dtype(self, name):
        t = self.types.get(name) or (h.np_dtype_to_tensor_dtype(self.consts[name].dtype) if name in self.consts else 0)
        if not t:
            raise Later("the type of %s" % name)
        return h.tensor_dtype_to_np_dtype(t)

    def reshape(self, x, shape):
        return self.op("Reshape", x, np.int64(shape))

    def reduce(self, kind, x, axes, keep=1):
        """ReduceSum, ReduceMean, ... with `axes` where this opset has them."""
        if self.opset >= (13 if kind == "ReduceSum" else 18):
            return self.op(kind, x, np.int64(axes), keepdims=keep)
        return self.op(kind, x, axes=list(axes), keepdims=keep)

    def clip(self, x, lo, hi):
        t = self.dtype(x)
        return self.op("Clip", x, t.type(lo), t.type(hi)) if self.opset >= 11 else self.op("Clip", x, min=lo, max=hi)


RULES = {}


def rule(*kinds):
    def put(f):
        RULES.update((k, f) for k in kinds)
        return f
    return put


@rule("Dropout")
def dropout(c, n, a):
    if len(n.input) > 2 and n.input[2] and c.value(n.input[2]).any():
        raise NotImplementedError("Dropout in training mode")
    return [n.input[0]] + [c.const(np.ones(c.shape(n.input[0]), np.bool_))] * (len(n.output) - 1)


@rule("Sum", "Mean")
def total(c, n, a):
    y = n.input[0]
    for x in n.input[1:]:
        y = c.op("Add", y, x)
    return [c.op("Mul", y, c.dtype(n.input[0]).type(1 / len(n.input))) if n.op_type == "Mean" else y]


@rule("Reciprocal")
def reciprocal(c, n, a):
    return [c.op("Div", c.dtype(n.input[0]).type(1), n.input[0])]


@rule("Expm1")
def expm1(c, n, a):
    return [c.op("Sub", c.op("Exp", n.input[0]), c.dtype(n.input[0]).type(1))]


@rule("Log1p")
def log1p(c, n, a):
    return [c.op("Log", c.op("Add", n.input[0], c.dtype(n.input[0]).type(1)))]


@rule("Size")
def size(c, n, a):
    return [c.const(np.int64(np.prod(c.shape(n.input[0]))))]


@rule("EyeLike")
def eye(c, n, a):
    t = h.tensor_dtype_to_np_dtype(a["dtype"]) if "dtype" in a else c.dtype(n.input[0])
    return [c.const(np.eye(*c.shape(n.input[0]), k=a.get("k", 0), dtype=t))]


@rule("Trilu")
def triangle(c, n, a):
    x, t = n.input[0], c.dtype(n.input[0])
    k = int(c.value(n.input[1]).reshape(-1)[0]) if len(n.input) > 1 and n.input[1] else 0
    keep = (np.triu if a.get("upper", 1) else np.tril)(np.ones(c.shape(x)[-2:], np.bool_), k)
    return [c.op("Where", keep, x, t.type(0))]  # not a product: it may hold infinities


@rule("LpNormalization")
def lp_normalize(c, n, a):
    x = n.input[0]
    size = c.reduce("ReduceL%d" % a.get("p", 2), x, [a.get("axis", -1) % len(c.shape(x))])
    return [c.op("Div", x, c.op("Max", size, c.dtype(x).type(1e-6)))]


def power(c, x, p):
    return c.op("Mul", x, x) if p == 2 else c.op("Abs", x) if p == 1 else c.op("Pow", c.op("Abs", x), c.dtype(x).type(p))


@rule("GlobalLpPool", "LpPool")
def lp_pool(c, n, a):
    x, p, t = n.input[0], a.pop("p", 2), c.dtype(n.input[0]).type
    if n.op_type == "GlobalLpPool":
        y = c.reduce("ReduceSum", power(c, x, p), range(2, len(c.shape(x))))
    else:
        y = c.op("AveragePool", power(c, x, p), count_include_pad=1, **a)
        y = c.op("Mul", y, t(np.prod(a["kernel_shape"])))
    return [y if p == 1 else c.op("Sqrt", y) if p == 2 else c.op("Pow", y, t(1 / p))]


@rule("AveragePool")
def dilated_average(c, n, a):
    """With dilations as a depthwise convolution; other pools are the IR's own."""
    if all(d == 1 for d in a.get("dilations", [1])):
        return None
    x, kernel = n.input[0], a["kernel_shape"]
    if a.get("ceil_mode", 0):
        raise NotImplementedError("AveragePool with dilations and ceil_mode")
    channels, t = c.shape(x)[1], c.dtype(x)
    same = {k: a[k] for k in ("pads", "strides", "dilations", "auto_pad") if k in a}
    ones = np.ones([1, 1] + list(kernel), np.float32)
    k = np.broadcast_to(ones, [channels, 1] + list(kernel)) / np.float32(ones.size)
    y = c.op("Conv", x, k.astype(t), group=channels, **same)
    if a.get("count_include_pad", 0) or not any(a.get("pads", [0])) and a.get("auto_pad", b"NOTSET") in (b"NOTSET", b"VALID"):
        return [y]
    inside = h.make_node("Conv", ["i", "k"], ["o"], **same)
    share = evaluate(inside, dict(i=np.ones([1, 1] + c.shape(x)[2:], np.float32), k=ones), c.opset)
    return [c.op("Mul", y, (ones.size / share).astype(t))]


def evaluate(node, values, opset):
    from onnx.reference import ReferenceEvaluator
    g = h.make_graph([node], "g", [h.make_tensor_value_info(k, 1, v.shape) for k, v in values.items()],
                     [h.make_tensor_value_info(node.output[0], 1, None)])
    return ReferenceEvaluator(h.make_model(g, opset_imports=[h.make_opsetid("", opset)])).run(None, values)[0]


@rule("ConvTranspose")
def deconvolution(c, n, a):
    """`auto_pad` and `output_shape` as pads."""
    auto = a.pop("auto_pad", b"NOTSET").decode()
    want = a.pop("output_shape", None)
    if auto == "NOTSET" and want is None:
        return None
    size, kernel = c.shape(n.input[0])[2:], c.shape(n.input[1])[2:]
    k = len(size)
    strides, dilations, extra = a.get("strides", [1] * k), a.get("dilations", [1] * k), a.get("output_padding", [0] * k)
    full = [s * (i - 1) + e + (w - 1) * d + 1 for s, i, e, w, d in zip(strides, size, extra, kernel, dilations)]
    if want is None:
        want = full if auto == "VALID" else [i * s for i, s in zip(size, strides)]
    cut = [f - w for f, w in zip(full, want[-k:])]
    if min(cut) < 0:
        raise NotImplementedError("ConvTranspose larger than its kernels reach")
    less, more = [v // 2 for v in cut], [v - v // 2 for v in cut]
    a["pads"] = less + more if auto == "SAME_UPPER" else more + less
    return [c.op("ConvTranspose", *n.input, **a)]


@rule("Concat")
def partial_shortcut(c, n, a):
    """Slices of x joined again, y added to the first (ReXNet's shortcut to some of the channels), as x plus y padded. The
    driver's compiler takes the join as it is and gives wrong values."""
    if len(n.input) != 2:
        return None

    def sliced(name):
        s = c.producer.get(name)
        if s is None or s.op_type != "Slice" or len(s.input) < 4 or any(i and i not in c.consts for i in s.input[1:]):
            return None
        start, end, axes = (c.consts[i].reshape(-1).tolist() for i in s.input[1:4])
        if len(axes) != 1 or len(s.input) > 4 and s.input[4] and c.consts[s.input[4]].reshape(-1)[0] != 1:
            return None
        return s.input[0], axes[0] % len(c.shape(name)), start[0], end[0]

    add, rest = c.producer.get(n.input[0]), sliced(n.input[1])
    if add is None or add.op_type != "Add" or rest is None:
        return None
    for part, y in (add.input, add.input[::-1]):
        first = sliced(part)
        if first is None or first[:2] != rest[:2] or c.shape(y) != c.shape(part):
            continue
        (x, axis, start, end), size = first, c.shape(first[0])
        if axis != a["axis"] % len(size) or start != 0 or not 0 < end == rest[2] or rest[3] < size[axis] or end >= size[axis]:
            continue
        zeros = np.zeros([size[axis] - end if k == axis else d for k, d in enumerate(size)], c.dtype(x))
        return [c.op("Add", x, c.op("Concat", y, zeros, axis=axis))]
    return None


def hardmax(c, n, a):
    x, axis = n.input[0], a.get("axis", -1)
    shape = c.shape(x)
    best = c.op("ArgMax", x, axis=axis, keepdims=0)
    return [c.op("OneHot", best, np.int64(shape[axis]), np.array([0, 1], c.dtype(x)), axis=axis)]


@rule("Einsum")
def einsum(c, n, a):
    """Transposes, products and sums: every operand on the axes of all letters, joined two by two."""
    text = a["equation"].decode().replace(" ", "")
    left, _, out = text.partition("->")
    terms = left.split(",")
    if "." in text or any(len(set(t)) != len(t) for t in terms):
        raise NotImplementedError("Einsum %s" % text)
    if "->" not in text:
        out = "".join(sorted(k for k in set(left) - {","} if left.count(k) == 1))
    size = {}
    for t, i in zip(terms, n.input):
        size.update((k, d) for k, d in zip(t, c.shape(i)) if d != 1 or k not in size)

    def to(x, have, want):
        return x if have == want else c.op("Transpose", x, perm=[have.index(k) for k in want])

    def drop(x, have, gone):
        if not gone:
            return x, have
        kept = [k for k in have if k not in gone]
        y = c.reduce("ReduceSum", to(x, have, kept + gone), range(len(kept), len(have)), 0) if kept else c.reduce(
            "ReduceSum", x, range(len(have)), 0)
        return y, kept

    def spread(x, term):
        if all(d == size[k] for k, d in zip(term, c.shape(x))):
            return x
        return c.op("Expand", x, np.int64([size[k] for k in term]))

    x, have = spread(n.input[0], terms[0]), list(terms[0])
    for k, (t, i) in enumerate(zip(terms[1:], n.input[1:])):
        y, other = spread(i, t), list(t)
        later = set(out).union(*terms[k + 2:])
        x, have = drop(x, have, [k for k in have if k not in later and k not in other])
        y, other = drop(y, other, [k for k in other if k not in later and k not in have])
        batch = [k for k in have if k in other and k in later]
        summed = [k for k in have if k in other and k not in later]
        rows, cols = [k for k in have if k not in other], [k for k in other if k not in have]
        count = lambda ks: int(np.prod([size[k] for k in ks]))  # noqa: E731
        x = c.reshape(to(x, have, batch + rows + summed), [count(batch), count(rows), count(summed)])
        y = c.reshape(to(y, other, batch + summed + cols), [count(batch), count(summed), count(cols)])
        have = batch + rows + cols
        x = c.reshape(c.op("MatMul", x, y), [size[k] for k in have])
    x, have = drop(x, have, [k for k in have if k not in out])
    return [to(x, have, list(out))]


@rule("STFT")
def spectrum(c, n, a):
    """Frames times the window times sines and cosines: one 1-D convolution."""
    x, step = n.input[0], int(c.value(n.input[1]))
    shape = c.shape(x)
    window = c.value(n.input[2]) if len(n.input) > 2 and n.input[2] else None
    size = int(c.value(n.input[3])) if len(n.input) > 3 and n.input[3] else len(window)
    if len(shape) == 3 and shape[2] != 1:
        raise NotImplementedError("STFT of a complex signal")
    bins = size // 2 + 1 if a.get("onesided", 1) else size
    k = fourier(size, 0)[:, :bins].reshape(-1, size) * (1 if window is None else window)
    y = c.op("Conv", c.reshape(x, [shape[0], 1, shape[1]]), k[:, None].astype(c.dtype(x)), strides=[step])
    frames = (shape[1] - size) // step + 1
    return [c.op("Transpose", c.reshape(y, [shape[0], 2, bins, frames]), perm=[0, 3, 2, 1])]


def fourier(size, inverse):
    """[real and imaginary part, bin, sample]"""
    w = np.exp((2j if inverse else -2j) * np.pi * (np.outer(np.arange(size), np.arange(size)) % size) / size)
    return np.stack([w.real, w.imag]) / (size if inverse else 1)


@rule("DFT")
def transform(c, n, a):
    x = n.input[0]
    shape, t = c.shape(x), c.dtype(x)
    rank = len(shape)
    if len(n.input) > 2 and n.input[2]:
        axis = int(c.value(n.input[2]).reshape(-1)[0]) % rank
    else:
        axis = a.get("axis", 1 if c.opset < 20 else -2) % rank
    size, inverse = shape[axis], a.get("inverse", 0)
    if len(n.input) > 1 and n.input[1] and int(c.value(n.input[1]).reshape(-1)[0]) != size:
        raise NotImplementedError("DFT of another length than its input's")
    if a.get("onesided", 0) and inverse:
        raise NotImplementedError("an inverse onesided DFT")
    bins = size // 2 + 1 if a.get("onesided", 0) else size
    re, im = fourier(size, inverse)[:, :bins].astype(t)
    if shape[-1] == 1:
        k = np.concatenate([re, im])  # [2 bins, size]
    else:
        k = np.concatenate([np.concatenate([re, -im], 1), np.concatenate([im, re], 1)])
    rest = [d for d in range(rank - 1) if d != axis]
    y = c.op("Transpose", x, perm=rest + [rank - 1, axis])
    lead = [shape[d] for d in rest]
    y = c.op("MatMul", c.reshape(y, lead + [shape[-1] * size]), k.T) if lead else c.op(
        "MatMul", c.reshape(y, [1, shape[-1] * size]), k.T)
    now = rest + [rank - 1, axis]
    return [c.op("Transpose", c.reshape(y, lead + [2, bins]), perm=[now.index(d) for d in range(rank)])]


# ---- the integer operators of quantized models, as the float ones between conversions

def quantized(c, x, scale, zero):
    return c.op("QuantizeLinear", x, scale, zero)


def plain(c, x, scale, zero, axis=None):
    return c.op("DequantizeLinear", x, scale, zero, **({} if axis is None else dict(axis=axis)))


@rule("QuantizeLinear")
def quantize(c, n, a):
    """By a scale that the data decides (DynamicQuantizeLinear's); the IR writes constant ones."""
    x, scale, *zero = n.input
    if scale in c.consts:
        return None
    if len(c.shape(scale)) and np.prod(c.shape(scale)) > 1:
        raise NotImplementedError("QuantizeLinear by a computed scale an axis")
    kind = c.dtype(zero[0]) if zero and zero[0] else np.dtype(np.uint8)
    y = c.op("Round", c.op("Div", x, scale))
    if zero and zero[0]:
        y = c.op("Add", y, c.op("Cast", zero[0], to=1))
    lim = np.iinfo(kind)
    y = c.op("Max", c.op("Min", y, np.float32(lim.max)), np.float32(lim.min))
    return [c.op("Cast", y, to=h.np_dtype_to_tensor_dtype(kind))]


@rule("DequantizeLinear")
def dequantize(c, n, a):
    x, scale, *zero = n.input
    if scale in c.consts:
        return None
    if len(c.shape(scale)) and np.prod(c.shape(scale)) > 1:
        raise NotImplementedError("DequantizeLinear by a computed scale an axis")
    y = c.op("Cast", x, to=1)
    if zero and zero[0]:
        y = c.op("Sub", y, c.op("Cast", zero[0], to=1))
    return [c.op("Mul", y, scale)]


@rule("Softmax", "LogSoftmax", "Hardmax")
def flattened(c, n, a):
    """Before opset 13 these ran over all axes from `axis` on, 1 when not given."""
    x = n.input[0]
    if c.opset >= 13:
        return hardmax(c, n, a) if n.op_type == "Hardmax" else expand(c, n, a)
    shape = c.shape(x)
    axis = a.get("axis", 1) % len(shape)
    if axis < len(shape) - 1:
        y = c.op(n.op_type, c.op("Flatten", x, axis=axis), axis=1)
        return [c.reshape(y, shape)]
    if n.op_type == "Softmax":
        return None
    return hardmax(c, n, a) if n.op_type == "Hardmax" else [c.op("Log", c.op("Softmax", x, axis=axis))]


@rule("QLinearConv")
def qlinear_conv(c, n, a):
    x, xs, xz, w, ws, wz, ys, yz, *b = n.input
    ins = [plain(c, x, xs, xz), plain(c, w, ws, wz, 0)]
    if b and b[0]:
        ins.append(c.const((c.value(b[0]) * (c.value(xs).reshape(-1) * c.value(ws).reshape(-1))).astype(np.float32)))
    return [quantized(c, c.op("Conv", *ins, **a), ys, yz)]


@rule("QLinearMatMul")
def qlinear_matmul(c, n, a):
    x, xs, xz, w, ws, wz, ys, yz = n.input
    return [quantized(c, c.op("MatMul", plain(c, x, xs, xz), plain(c, w, ws, wz, len(c.shape(w)) - 1)), ys, yz)]


@rule("MatMulInteger", "ConvInteger")
def integer_product(c, n, a):
    """The products of values below 256 are exact in float32, and rounded where the NPU computes in fp16."""
    ins = []
    for k, x in enumerate(n.input[:2]):
        zero = n.input[2 + k] if len(n.input) > 2 + k and n.input[2 + k] else None
        zero = zero or c.const(np.zeros((), c.dtype(x)))
        if zero in c.consts and c.consts[zero].size == 1 or zero in c.new:
            ins.append(plain(c, x, np.float32(1), zero))
        else:
            ins.append(c.op("Sub", c.op("Cast", x, to=1), c.op("Cast", zero, to=1)))
    y = c.op("MatMul" if n.op_type == "MatMulInteger" else "Conv", *ins, **a)
    return [c.op("Cast", y, to=6)]


@rule("Mul")
def dynamic_product(c, n, a):
    """DynamicQuantizeLinear, MatMulInteger or ConvInteger, Cast and Mul by both scales: the float operator with the int8
    weights. The NPU gains nothing from a range it has to find first."""
    for y, scales in (n.input, n.input[::-1]):
        cast, both = c.producer.get(y), c.producer.get(scales)
        made = c.producer.get(cast.input[0]) if cast is not None and cast.op_type == "Cast" else None
        if made is None or made.op_type not in ("MatMulInteger", "ConvInteger") or both is None or both.op_type != "Mul":
            continue
        source = c.producer.get(made.input[0])
        if source is None or source.op_type != "DynamicQuantizeLinear" or source.output[0] != made.input[0]:
            continue
        ws = [i for i in both.input if i != source.output[1]]
        w = made.input[1]
        if len(ws) != 1 or ws[0] not in c.consts or w not in c.consts or len(made.input) < 3 or made.input[2] != source.output[2]:
            continue
        zero = made.input[3] if len(made.input) > 3 and made.input[3] else c.const(np.zeros((), c.consts[w].dtype))
        scale, conv = c.consts[ws[0]], made.op_type == "ConvInteger"
        if zero not in c.new and zero not in c.consts or scale.size > 1 and (conv or c.consts[w].ndim != 2):
            continue
        z = c.new.get(zero, c.consts.get(zero))
        if scale.size == 1:
            scale, z = scale.reshape(()), z.reshape(-1)[:1].reshape(()) if (z == z.reshape(-1)[0]).all() else z
        else:
            scale, z = scale.reshape(-1), np.broadcast_to(z.reshape(-1), scale.size)
        if z.ndim != scale.ndim:
            continue
        w = plain(c, w, scale, z, 1 if scale.ndim else None)
        attrs = {x.name: h.get_attribute_value(x) for x in made.attribute}
        return [c.op("Conv" if conv else "MatMul", source.input[0], w, **attrs)]
    return None


# ---- onnxruntime's own operators (com.microsoft), which its optimizer, its quantizer and its LLM exporter write

CONTRIB = {}
SAME_SHAPE = ("SimplifiedLayerNormalization", "SkipSimplifiedLayerNormalization", "SkipLayerNormalization", "RotaryEmbedding",
              "GroupQueryAttention", "Gelu", "FastGelu", "QuickGelu", "BiasGelu")  # of the first output and the first input
LOWEST = np.float32(-6e4)  # stands for minus infinity: fp16's end is 65504


def contrib(*kinds):
    def put(f):
        CONTRIB.update((k, f) for k in kinds)
        return f
    return put


def only(n, count, *names):
    if any(n.input[count:]):
        raise NotImplementedError("%s with more than %s" % (n.op_type, ", ".join(names)))


@contrib("SimplifiedLayerNormalization", "SkipSimplifiedLayerNormalization", "SkipLayerNormalization")
def contrib_norm(c, n, a):
    ins = list(n.input)
    if any(n.output[1:3]):
        raise NotImplementedError("%s with its mean as an output" % n.op_type)
    total = None
    if n.op_type.startswith("Skip"):
        total = c.op("Add", ins[0], ins[1])
        ins = [total] + ins[2:]
    if n.op_type == "SkipLayerNormalization":
        y = c.op("LayerNormalization", *ins, axis=-1, epsilon=a.get("epsilon", 1e-5))
    else:
        if a.get("axis", -1) != -1:
            raise NotImplementedError("%s along axis %d" % (n.op_type, a["axis"]))
        # Over the row's largest value first: fp16 holds the squares of 0.01 to 256, and hidden states go beyond on both sides.
        # Over a 64th of it: the driver multiplies by the reciprocal, which vanishes above 16384 (SmolLM2's reach 26000).
        peak = c.op("Mul", c.reduce("ReduceMax", c.op("Abs", ins[0]), [-1]), np.float32(1 / 64))
        peak = c.op("Max", peak, np.float32(1e-3))
        small = c.op("Div", ins[0], peak)
        eps = c.op("Div", np.float32(a.get("epsilon", 1e-5) ** 0.5), peak)
        mean = c.op("Add", c.reduce("ReduceMean", c.op("Mul", small, small), [-1]), c.op("Mul", eps, eps))
        size = c.op("Sqrt", c.op("Max", mean, np.float32(6.2e-5)))
        y = c.op("Mul", c.op("Div", small, size), ins[1])
        if len(ins) > 2 and ins[2]:
            y = c.op("Add", y, ins[2])
    return [y, "", "", total or ""][:len(n.output)]


def halves(c, x):
    """The two halves of the last axis."""
    return c.op("Split", x, outputs=2, axis=-1, **(dict(num_outputs=2) if c.opset >= 18 else {}))


def rotate(c, x, cos, sin, interleaved):
    """x [batch, heads, rows, size] turned by [batch or 1, 1, rows, size / 2]"""
    def join(u, v, shape):
        if not interleaved:
            return c.op("Concat", u, v, axis=-1)
        return c.reshape(stacked(c, [u, v], 4), shape)

    x, shape = x
    if interleaved:
        parts = c.reshape(x, shape[:-1] + [shape[-1] // 2, 2])
        u, v = (c.op("Gather", parts, np.int64(k), axis=4) for k in (0, 1))
    else:
        u, v = halves(c, x)
    return join(c.op("Sub", c.op("Mul", u, cos), c.op("Mul", v, sin)), c.op("Add", c.op("Mul", v, cos), c.op("Mul", u, sin)), shape)


def angles(c, positions, tables, rows):
    """cos and sin as [batch or 1, 1, rows, size / 2]; `positions` a name, or the first row's number"""
    out = []
    for t in tables:
        size = c.shape(t)[1]
        if isinstance(positions, str) and len(c.shape(positions)) == 2:
            out.append(c.reshape(c.op("Gather", t, positions, axis=0), [c.shape(positions)[0], 1, rows, size]))
        elif isinstance(positions, str):  # one number: the first row's
            at = c.op("Add", positions, np.arange(rows, dtype=np.int64))
            out.append(c.reshape(c.op("Gather", t, at, axis=0), [1, 1, rows, size]))
        else:
            out.append(c.const(c.value(t)[None, None, positions:positions + rows]))
    return out


@contrib("RotaryEmbedding")
def rotary(c, n, a):
    x, positions, *tables = n.input
    shape = c.shape(x)
    size = 2 * c.shape(tables[0])[1]
    if a.get("rotary_embedding_dim", 0) or a.get("scale", 1.0) != 1.0 or a.get("is_packed_batching", 0):
        raise NotImplementedError("RotaryEmbedding of a part, scaled or packed")
    if len(shape) == 4:
        cos, sin = angles(c, positions, tables, shape[2])
        return [rotate(c, (x, shape), cos, sin, a.get("interleaved", 0))]
    split = [shape[0], shape[1], shape[2] // size, size]
    cos, sin = angles(c, positions, tables, shape[1])
    y = c.op("Transpose", c.reshape(x, split), perm=[0, 2, 1, 3])
    y = rotate(c, (y, [split[k] for k in (0, 2, 1, 3)]), cos, sin, a.get("interleaved", 0))
    return [c.reshape(c.op("Transpose", y, perm=[0, 2, 1, 3]), shape)]


@contrib("GroupQueryAttention")
def grouped_attention(c, n, a):
    """Every row sees the past and the rows up to its own; padding belongs behind the text, where no row of it looks."""
    ins = list(n.input) + [""] * (11 - len(n.input))
    only(n, 11, "an attention bias")
    if a.get("softcap", 0) or a.get("smooth_softmax", 0) or a.get("qk_output", 0) or not a.get("causal", 1) or any(n.output[3:]):
        raise NotImplementedError("GroupQueryAttention with softcap, smooth_softmax, qk_output or without the causal mask")
    heads, groups = a["num_heads"], a["kv_num_heads"]
    batch, rows, width = c.shape(ins[0])
    size = width // heads

    def split(x, count):
        return c.op("Transpose", c.reshape(x, [batch, rows, count, size]), perm=[0, 2, 1, 3])

    q, k, v = split(ins[0], heads), split(ins[1], groups), split(ins[2], groups)
    past = c.shape(ins[3])[2] if ins[3] else 0
    if a.get("do_rotary", 0):
        cos, sin = angles(c, ins[9] or past, ins[7:9], rows)
        q, k = (rotate(c, (x, [batch, count, rows, size]), cos, sin, a.get("rotary_interleaved", 0))
                for x, count in ((q, heads), (k, groups)))
    if past:
        k, v = c.op("Concat", ins[3], k, axis=2), c.op("Concat", ins[4], v, axis=2)
    present, total = [k, v], past + rows
    if groups != heads:
        k, v = (c.reshape(c.op("Expand", c.reshape(x, [batch, groups, 1, total, size]), np.int64(
            [batch, groups, heads // groups, total, size])), [batch, heads, total, size]) for x in (k, v))
    scores = c.op("MatMul", q, c.op("Transpose", k, perm=[0, 1, 3, 2]))
    scores = c.op("Mul", scores, np.float32(a.get("scale", 0) or size ** -0.5))
    row, col = np.arange(rows)[:, None] + past, np.arange(total)
    window = a.get("local_window_size", -1)
    seen = (col <= row) & (col > row - window if window > 0 else True)
    scores = c.op("Add", scores, np.where(seen, np.float32(0), LOWEST)[None, None])
    if ins[10]:
        scores = c.op("Add", scores, ins[10])
    y = c.op("Transpose", c.op("MatMul", c.op("Softmax", scores, axis=-1), v), perm=[0, 2, 1, 3])
    return ([c.reshape(y, [batch, rows, width])] + present)[:len(n.output)]


@contrib("MatMulNBits")
def packed_product(c, n, a):
    """Weights in blocks of 2, 4 or 8 bits, as plain values here: onnx_npu.py may put them in int8 again."""
    x, w, scale, zero, *more = list(n.input) + [""] * 3
    bits, size, rows, cols = a.get("bits", 4), a["block_size"], a["N"], a["K"]
    if more[0]:
        raise NotImplementedError("MatMulNBits with a group index")

    def unpack(b, count):
        b = b.reshape(rows, -1)
        parts = [(b >> s) & (2 ** bits - 1) for s in range(0, 8, bits)]
        return np.stack(parts, -1).reshape(rows, -1)[:, :count]

    blocks = -(-cols // size)
    raw = c.value(w).reshape(rows, blocks, -1)
    values = np.stack([(raw >> s) & (2 ** bits - 1) for s in range(0, 8, bits)], -1).reshape(rows, blocks, -1)[:, :, :size]
    middle = np.full((rows, blocks), 2 ** (bits - 1)) if not zero else (
        unpack(c.value(zero), blocks) if c.value(zero).dtype == np.uint8 else c.value(zero).reshape(rows, blocks))
    k = (values.astype(np.float32) - middle[:, :, None].astype(np.float32)) * c.value(scale).reshape(rows, blocks, 1)
    y = c.op("MatMul", x, k.reshape(rows, -1)[:, :cols].T.astype(np.float32))
    return [c.op("Add", y, more[1]) if more[1] else y]


@contrib("Gelu", "FastGelu", "BiasGelu", "QuickGelu")
def contrib_gelu(c, n, a):
    x = c.op("Add", *n.input[:2]) if len(n.input) > 1 and n.input[1] else n.input[0]
    if n.op_type == "QuickGelu":
        return [c.op("Mul", x, c.op("Sigmoid", c.op("Mul", x, np.float32(a.get("alpha", 1.702)))))]
    if n.op_type == "FastGelu":
        u = c.op("Mul", c.op("Add", x, c.op("Mul", c.op("Mul", c.op("Mul", x, x), x), np.float32(0.044715))),
                 np.float32((2 / np.pi) ** 0.5))
        y = c.op("Tanh", u)
    else:
        y = c.op("Erf", c.op("Div", x, np.float32(2 ** 0.5)))
    return [c.op("Mul", c.op("Mul", x, c.op("Add", y, np.float32(1))), np.float32(0.5))]


@contrib("FusedMatMul")
def fused_product(c, n, a):
    if a.get("transBatchA", 0) or a.get("transBatchB", 0):
        raise NotImplementedError("FusedMatMul with transposed batches")
    ins = []
    for x, turned in zip(n.input, (a.get("transA", 0), a.get("transB", 0))):
        rank = len(c.shape(x))
        ins.append(c.op("Transpose", x, perm=list(range(rank - 2)) + [rank - 1, rank - 2]) if turned and rank > 1 else x)
    y = c.op("MatMul", *ins)
    return [y if a.get("alpha", 1.0) == 1 else c.op("Mul", y, np.float32(a["alpha"]))]


@contrib("FusedConv")
def fused_conv(c, n, a):
    only(n, 3, "a bias")
    kind, given = a.pop("activation", b"").decode(), a.pop("activation_params", [])
    y = c.op("Conv", *n.input, **a)
    if kind == "Clip":
        y = c.op("Clip", y, *[np.float32(v) for v in given]) if c.opset >= 11 else c.op("Clip", y, min=given[0], max=given[1])
    elif kind:
        names = {"LeakyRelu": ["alpha"], "HardSigmoid": ["alpha", "beta"]}.get(kind, [])
        y = c.op(kind, y, **dict(zip(names, given)))
    return [y]


@contrib("QLinearAdd", "QLinearMul")
def qlinear_pair(c, n, a):
    ins = [plain(c, *n.input[k:k + 3]) for k in (0, 3)]
    return [quantized(c, c.op(n.op_type[7:], *ins), *n.input[6:8])]


@contrib("QLinearGlobalAveragePool", "QLinearAveragePool", "QLinearSigmoid", "QLinearLeakyRelu", "QLinearSoftmax")
def qlinear_one(c, n, a):
    if a.pop("channels_last", 0) or a.pop("opset", 13) < 13:
        raise NotImplementedError("%s with channels last or an old Softmax" % n.op_type)
    return [quantized(c, c.op(n.op_type[7:], plain(c, *n.input[:3]), **a), *n.input[3:5])]


@contrib("QLinearConcat")
def qlinear_concat(c, n, a):
    parts = [plain(c, *n.input[k:k + 3]) for k in range(2, len(n.input), 3)]
    return [quantized(c, c.op("Concat", *parts, axis=a["axis"]), *n.input[:2])]


# ---- control flow that the constants decide

def bodies(c, g, prefix, given):
    """Copy a subgraph's nodes into this graph with its inputs bound to `given`; returns the names of its outputs."""
    names = dict(given)
    for i in g.initializer:
        names[i.name] = c.const(numpy_helper.to_array(i))

    def copy(nodes, names):
        for n in nodes:
            m = onnx.NodeProto()
            m.CopyFrom(n)
            m.input[:] = [names.get(i, i) for i in n.input]
            for k, o in enumerate(n.output):
                if o:
                    names[o] = "%s/%s" % (prefix, o)
                    m.output[k] = names[o]
            for at in m.attribute:
                for sub in [at.g] if at.type == onnx.AttributeProto.GRAPH else []:
                    capture(sub, names)
            m.name = ""
            yield m

    c.nodes.extend(copy(g.node, names))
    return [names.get(o.name, o.name) for o in g.output]


def capture(g, names):
    """Rename what a nested subgraph reads from outside of it."""
    own = {i.name for i in list(g.input) + list(g.initializer)}
    for n in g.node:
        n.input[:] = [i if i in own else names.get(i, i) for i in n.input]
        own.update(n.output)
        for at in n.attribute:
            if at.type == onnx.AttributeProto.GRAPH:
                capture(at.g, {k: v for k, v in names.items() if k not in own})
    for o in g.output:
        if o.name not in own and o.name in names:
            g.node.append(h.make_node("Identity", [names[o.name]], [o.name]))


@rule("If")
def branch(c, n, a):
    taken = "then_branch" if c.value(n.input[0]).reshape(-1)[0] else "else_branch"
    return bodies(c, a[taken], c.name("if"), {})


def lasting(g):
    """Whether a loop's body never ends it: its condition is the one it got, or true."""
    made, name = {o: n for n in g.node for o in n.output}, g.output[0].name
    while name in made and made[name].op_type in ("Identity", "Cast"):
        name = made[name].input[0]
    if name == g.input[1].name:
        return True
    if name in made and made[name].op_type == "Constant":
        return bool(numpy_helper.to_array(h.get_attribute_value(made[name].attribute[0])).all())
    return any(i.name == name and numpy_helper.to_array(i).all() for i in g.initializer)


def stacked(c, parts, axis=0):
    if c.opset >= 13:
        return c.op("Concat", *[c.op("Unsqueeze", p, np.int64([axis])) for p in parts], axis=axis)
    return c.op("Concat", *[c.op("Unsqueeze", p, axes=[axis]) for p in parts], axis=axis)


LONGEST = 1024


@rule("Loop")
def loop(c, n, a):
    count, going = n.input[0], n.input[1] if len(n.input) > 1 else ""
    if not count or not lasting(a["body"]):
        raise NotImplementedError("a Loop whose end the data decides")
    count, body = int(c.value(count).reshape(-1)[0]), a["body"]
    if going and not c.value(going).all():
        count = 0
    state, scans = list(n.input[2:]), []
    if not 0 < count <= LONGEST and (count or len(n.output) > len(state)):
        raise NotImplementedError("a Loop of %d turns" % count)
    true = c.const(np.bool_(True))
    for k in range(count):
        inner = [i.name for i in body.input]
        got = bodies(c, body, c.name("turn"), dict(zip(inner, [c.const(np.int64(k)), true] + state)))
        state, scan = got[1:1 + len(state)], got[1 + len(state):]
        scans.append(scan)
    return state + [stacked(c, s) for s in zip(*scans)]


@rule("Scan")
def scan(c, n, a):
    body, m = a["body"], a["num_scan_inputs"]
    if any(a.get("scan_input_axes", [])) or any(a.get("scan_output_axes", [])) or c.opset < 9:
        raise NotImplementedError("Scan along another axis than the first")
    state, xs = list(n.input[:len(n.input) - m]), list(n.input[len(n.input) - m:])
    count = c.shape(xs[0])[0]
    if not 0 < count <= LONGEST:
        raise NotImplementedError("a Scan of %d turns" % count)
    back = a.get("scan_input_directions", [0] * m)
    outs = []
    for k in range(count):
        parts = [c.op("Gather", x, np.int64(count - 1 - k if b else k), axis=0) for x, b in zip(xs, back)]
        got = bodies(c, body, c.name("turn"), dict(zip([i.name for i in body.input], state + parts)))
        state = got[:len(state)]
        outs.append(got[len(state):])
    turn = a.get("scan_output_directions", [0] * len(outs[0]))
    return state + [stacked(c, s[::-1] if b else s) for s, b in zip(zip(*outs), turn)]


# What the IR has, or a rule above: of the operators the standard defines as functions, the others are expanded.
NATIVE = {"Clip", "Elu", "Gelu", "GreaterOrEqual", "HardSigmoid", "HardSwish", "LayerNormalization", "LeakyRelu", "LessOrEqual",
          "Mish", "PRelu", "ReduceL1", "ReduceL2", "Relu", "Softmax", "Softplus"}
UNFIXED = {"NonZero": "the number of results", "NonMaxSuppression": "the number of results", "Unique": "the number of results",
           "Compress": "the number of results", "Bernoulli": "random", "RandomNormalLike": "random",
           "RandomUniformLike": "random", "If": "the branch", "Loop": "the turns"}


def current(model, least=9, target=9):
    """A model of an opset before `least` in the forms of `target`, which shape inference and the rules know."""
    opset = next(o for o in model.opset_import if o.domain in ("", "ai.onnx"))
    if opset.version >= least:
        return model
    plain = opset.version < target <= 9
    for n in model.graph.node:  # what opsets before 9 wrote, and shape inference and onnx's converter do not take
        kept = [x for x in n.attribute if x.name not in ("consumed_inputs", "is_test", "spatial")]
        plain = plain and not (n.op_type in ("Upsample", "Reshape") and len(n.input) < 2) and not any(
            x.name == "axis" and n.op_type in ("Add", "Sub", "Mul", "Div", "Pow", "PRelu") for x in kept)
        del n.attribute[:]
        n.attribute.extend(x for x in kept if x.name != "broadcast" or not plain)
    if plain:
        nodes = []
        for k, n in enumerate(model.graph.node):
            if n.op_type == "Gemm" and opset.version < 7:  # took a map as rows
                nodes.append(h.make_node("Flatten", [n.input[0]], ["%s/flat_%d" % (n.input[0], k)]))
                n.input[0] = nodes[-1].output[0]
            nodes.append(n)
        del model.graph.node[:]
        model.graph.node.extend(nodes)
        opset.version = target
        return model
    return onnx.version_converter.convert_version(onnx.shape_inference.infer_shapes(model), target)


MOVED = ("Squeeze", "Unsqueeze", "Split", "ReduceSum", "ReduceMean", "ReduceMax", "ReduceMin", "ReduceProd", "ReduceL1",
         "ReduceL2", "ReduceLogSum", "ReduceLogSumExp", "ReduceSumSquare", "Pad", "Slice", "Clip", "TopK")  # attributes to inputs


def definition(n, opset, types):
    """The function that defines an operator in the standard, and the opset it is written in; None when it is primitive."""
    if n.domain not in ("", "ai.onnx") or n.op_type in NATIVE or not onnx.defs.has(n.op_type):
        return None
    s = onnx.defs.get_schema(n.op_type, opset)

    def pick(versions):
        return max([v for v in versions if v <= opset], default=min(versions))

    if s.has_function:
        v = pick(s.function_opset_versions)
        raw = s.get_function_with_opset_version(v)
    elif s.has_context_dependent_function:
        v = pick(s.context_dependent_function_opset_versions)
        if any(i and not types.get(i) for i in n.input):
            raise Later("types")
        given = [h.make_tensor_type_proto(types[i], None).SerializeToString() if i else b"" for i in n.input]
        raw = s.get_context_dependent_function_with_opset_version(v, n.SerializeToString(), given)
    else:
        return None
    f = onnx.FunctionProto()
    f.ParseFromString(raw)
    return s, f, v


def expand(c, n, a):
    """An operator from the standard's definition of it."""
    types = {i: h.np_dtype_to_tensor_dtype(c.consts[i].dtype) if i in c.consts else c.types.get(i) for i in n.input}
    found = definition(n, c.opset, types)
    if found is None:
        return None
    schema, f, version = found
    if version > c.opset and any(m.op_type in MOVED for m in f.node):
        raise NewerOpset(version)
    given = {x.name: x for x in n.attribute}
    default = {k: v.default_value for k, v in schema.attributes.items() if v.default_value.type}
    g = onnx.GraphProto()
    for m in f.node:
        m2 = g.node.add()
        m2.CopyFrom(m)
        del m2.attribute[:]
        for x in m.attribute:
            if x.ref_attr_name:
                source = given.get(x.ref_attr_name, default.get(x.ref_attr_name))
                if source is None:
                    continue
                x2 = onnx.AttributeProto()
                x2.CopyFrom(source)
                x2.name = x.name
                x = x2
            m2.attribute.append(x)
    g.output.extend(h.make_empty_tensor_value_info(o) for o in f.output)
    return bodies(c, g, c.name(n.op_type), dict(zip(f.input, list(n.input) + [""] * len(f.input))))


def outline(model):
    """The model for shape inference alone: large constants as inputs, since each pass copies all, and operators that onnx does
    not know as Identity where that gives their shape."""
    m = onnx.ModelProto()
    m.opset_import.extend(model.opset_import)
    m.ir_version = model.ir_version
    g, m.graph.name = model.graph, "outline"
    m.graph.input.extend(g.input)
    m.graph.output.extend(g.output)
    m.graph.value_info.extend(g.value_info)
    have = {i.name for i in g.input}
    for i in g.initializer:
        if math.prod(i.dims) <= 1024:
            m.graph.initializer.append(i)
        elif i.name not in have:
            m.graph.input.append(h.make_tensor_value_info(i.name, i.data_type, i.dims))
    for n in g.node:
        if n.op_type in SAME_SHAPE and (n.domain == "com.microsoft" or not onnx.defs.has(n.op_type)):
            m.graph.node.append(h.make_node("Identity", [n.input[0]], [n.output[0]]))
        else:
            m.graph.node.append(n)
    return m


class NewerOpset(Exception):
    """The definition is written in a later opset than the model's."""


@rule("CastLike")
def cast_like(c, n, a):
    return [c.op("Cast", n.input[0], to=h.np_dtype_to_tensor_dtype(c.dtype(n.input[1])))]


def lower(nodes, opset, shapes, types, consts, outputs):
    """One pass of the rules: (nodes, new constants), or None when no rule applied."""
    out, new, changed = [], {}, False
    producer = {o: n for n in nodes for o in n.output}
    for n in nodes:
        c, made = Context(n, opset, shapes, types, consts, producer), None
        rules = CONTRIB if n.domain == "com.microsoft" or n.op_type in CONTRIB and not onnx.defs.has(n.op_type) else RULES
        if n.op_type in rules or n.domain in ("", "ai.onnx"):
            try:
                made = rules.get(n.op_type, expand)(c, n, {x.name: h.get_attribute_value(x) for x in n.attribute})
            except Later:
                pass
        if made is None:
            out.append(n)
            continue
        changed = True
        names = {}  # the nodes written here take the names of the node's outputs
        own = {o for m in c.nodes for o in m.output}
        for y, o in zip(made, n.output):
            if o and y in own and y not in names:
                names[y] = o
            elif o and y:
                c.nodes.append(h.make_node("Identity", [y], [o]))
        for m in c.nodes:
            m.input[:] = [names.get(i, i) for i in m.input]
            m.output[:] = [names.get(i, i) for i in m.output]
            for at in m.attribute:
                if at.type == onnx.AttributeProto.GRAPH:
                    capture(at.g, names)
        out.extend(c.nodes)
        new.update(c.new)
    return (alive(out, outputs), new) if changed else None


def reads(n):
    """What a node reads, its subgraphs included (their own names too, which does no harm)."""
    inner = [i for a in n.attribute if a.type == onnx.AttributeProto.GRAPH
             for i in [o.name for o in a.g.output] + [i for m in a.g.node for i in reads(m)]]
    return list(n.input) + inner


def alive(nodes, outputs):
    need, kept = set(outputs), []
    for n in reversed(nodes):
        if need.intersection(n.output):
            need.update(reads(n))
            kept.append(n)
    return kept[::-1]
