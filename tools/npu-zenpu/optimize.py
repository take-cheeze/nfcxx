"""ONNX to ONNX rewrites that make any model faster on the Intel NPU. They compute the same function, but for rounding.

    model = optimize.rewrite(onnx.load(path))     # then zenpu.compile_onnx(model)

- `rows`: linear layers on a 2-D input get a leading 1.
- `gelu`: the erf formula as one operator, a quantizer's conversions inside it dropped.
- `layout`: channels-last regions (Transpose to NHWC, linear layers, norms, elementwise operators, Transpose back) become
  NCHW, and their linear layers 1x1 convolutions. The compiler runs a MatMul on a 4-D map far slower.
- `norms`: LayerNorm over the channels of a map as convolutions, with 1 / sqrt of a one-channel map left to SHAVE.
- `reductions`: an L2 norm over a map's pixels as strided depthwise averages.
- `trim`: a quantized model's conversions only where an operator runs in int8. Not always a gain.
- `int8_weights`: weights of the convolutions and linear layers in int8, one scale an output channel.
- `uint8_inputs`: chosen inputs of convolutions and linear layers through uint8, by calibrated ranges.
- `drift` and `rebias`: what quantizing a layer adds to its output on average, a channel, taken off its bias.

Which ones pay depends on the model; onnx_npu.py measures that on the device.
"""
import copy

import numpy as np
import onnx
from onnx import helper as h
from onnx import numpy_helper, shape_inference

import lower
import ov_ir

BINARY = ("Add", "Sub", "Mul", "Div", "Pow", "Max", "Min")
UNARY = ("Relu", "Sigmoid", "Tanh", "Exp", "Erf", "Abs", "Log", "Sqrt", "Neg", "Gelu", "HardSwish", "HardSigmoid", "Elu",
         "LeakyRelu", "Softplus", "Mish", "Clip", "Identity", "Floor", "Ceil", "Reciprocal")
REDUCE = ("ReduceMean", "ReduceSum", "ReduceL2", "ReduceMax", "ReduceMin")
WEIGHTED = ("Conv", "ConvTranspose", "MatMul", "Gemm")
INT8 = WEIGHTED + ("Add", "MaxPool", "AveragePool", "GlobalAveragePool", "Concat", "Relu", "Clip", "Flatten", "Reshape",
                   "Transpose", "Squeeze", "Unsqueeze")  # operators that run on int8, or only move it
TO_NHWC, TO_NCHW = [0, 2, 3, 1], [0, 3, 1, 2]
NORM_CHANNELS = 256  # wider LayerNorms lose too much in fp16 as convolutions (the mean of the squares)
KERNEL = 8  # the largest averaging window worth using


class Graph:
    """A simplified model's nodes, constants and shapes, with the edits the passes need."""

    def __init__(self, model, dims=None):
        self.model = ov_ir.simplify(model, dims)
        if any(o.version < 13 for o in self.model.opset_import if o.domain in ("", "ai.onnx")):  # int8 weights with a scale
            try:                                                                                # a channel came with 13
                self.model = ov_ir.simplify(lower.current(self.model, 13, 13))
            except RuntimeError:  # onnx's converter does not know every operator
                pass
        self.opset = next(o.version for o in self.model.opset_import if o.domain in ("", "ai.onnx"))
        self.consts = {i.name: numpy_helper.to_array(i) for i in self.g.initializer if i.data_type not in (21, 22)}
        self.packed = [i for i in self.g.initializer if i.data_type in (21, 22)]
        self.nodes = list(self.g.node)
        self.names = {n for x in self.nodes for n in list(x.input) + list(x.output)} | set(self.consts)
        self.count = 0
        self.refresh()

    @property
    def g(self):  # not kept: a deep copy would part it from its model
        return self.model.graph

    def refresh(self):
        """Shapes, producers and consumers of the graph as it is."""
        self.sync()
        inferred = shape_inference.infer_shapes(self.model, data_prop=True).graph
        self.shapes, self.types = {}, {}
        for vi in list(inferred.input) + list(inferred.value_info) + list(inferred.output):
            t = vi.type.tensor_type
            self.shapes[vi.name], self.types[vi.name] = [d.dim_value for d in t.shape.dim], t.elem_type
        self.shapes.update((k, list(v.shape)) for k, v in self.consts.items())
        self.producer = {o: n for n in self.nodes for o in n.output}
        self.users = {}
        for n in self.nodes:
            for i in n.input:
                self.users.setdefault(i, []).append(n)
        self.results = {o.name for o in self.g.output}

    def sync(self):
        """Drop what no output needs, and write the rest back to the model."""
        need, kept = {o.name for o in self.g.output}, []
        for n in reversed(self.nodes):
            if need.intersection(n.output):
                need.update(n.input)
                kept.append(n)
        self.nodes = kept[::-1]
        self.consts = {k: v for k, v in self.consts.items() if k in need}
        del self.g.node[:], self.g.initializer[:], self.g.value_info[:]
        self.g.node.extend(self.nodes)
        self.g.initializer.extend(self.packed + [numpy_helper.from_array(np.ascontiguousarray(v), k)
                                                if v.ndim else numpy_helper.from_array(v, k) for k, v in self.consts.items()])

    def name(self, hint):
        self.count += 1
        while "%s_%d" % (hint, self.count) in self.names:
            self.count += 1
        name = "%s_%d" % (hint, self.count)
        self.names.add(name)
        return name

    def const(self, a, hint="const"):
        """A constant's name; an equal small one is shared."""
        a = np.asarray(a)
        key = (a.dtype.str, a.shape, a.tobytes()) if a.nbytes < 1 << 20 else None
        table = self.__dict__.setdefault("shared", {})
        if key in table:
            self.consts[table[key]] = a
            return table[key]
        name = self.name(hint)
        self.consts[name] = a
        if key:
            table[key] = name
        return name

    def copy(self):
        """One to edit apart; the constants' arrays are shared."""
        new = copy.copy(self)
        new.model = onnx.ModelProto()
        new.model.CopyFrom(self.model)
        new.consts, new.names, new.shared = dict(self.consts), set(self.names), dict(self.__dict__.get("shared", {}))
        new.nodes = list(new.g.node)
        new.refresh()
        return new

    def replace(self, rule):
        """Rebuild the node list: `rule(node, op)` returns True when it wrote the node's outputs itself through `op`."""
        out = []

        def op(kind, inputs, output=None, **attrs):
            output = output or self.name(kind.lower())
            out.append(h.make_node(kind, inputs, [output], **attrs))
            return output

        op.nodes = out
        changed = False
        for n in self.nodes:
            if rule(n, op):
                changed = True
            else:
                out.append(n)
        self.nodes = out
        self.refresh()
        return changed


def quantized(g):
    return any(n.op_type == "QuantizeLinear" for n in g.nodes)


def trim(g, keep=INT8):
    """A quantized model's Quantize / Dequantize pairs only where an operator of `keep` reads them. Quantizers wrap every
    operator; one without an int8 form gets conversions for nothing. A Concat keeps them when its inputs share one scale (the
    driver's compiler aborts on some that do not). Constants but the weights of `WEIGHTED` operators are dequantized here."""
    clamped = {}

    def raw(name, op):
        """What was quantized to make `name`, clamped to the range, or None. The clamp matters: quantizers drop a Relu whose
        work the range does."""
        d = g.producer.get(name)
        q = g.producer.get(d.input[0]) if d is not None and d.op_type == "DequantizeLinear" else None
        if q is None or q.op_type != "QuantizeLinear" or q.input[1] not in g.consts or g.consts[q.input[1]].size != 1:
            return None
        if name not in clamped:
            s = float(g.consts[q.input[1]].reshape(()))
            z = g.consts[q.input[2]].reshape(()) if len(q.input) > 2 and q.input[2] else np.uint8(0)
            lim = np.iinfo(z.dtype)
            clamped[name] = op("Clip", [q.input[0]] + [g.const(np.float32((v - int(z)) * s)) for v in (lim.min, lim.max)])
        return clamped[name]

    def same_scale(n):
        d = [g.producer.get(i) for i in n.input]
        if any(k is None or k.op_type != "DequantizeLinear" for k in d):
            return False
        return all(np.array_equal(g.consts.get(a), g.consts.get(b)) for k in d for a, b in zip(k.input[1:], d[0].input[1:]))

    values = {}

    def rule(n, op):
        if n.op_type in ("QuantizeLinear", "DequantizeLinear"):
            return False
        native = n.op_type in keep and (n.op_type != "Concat" or same_scale(n))
        ins = []
        for k, i in enumerate(n.input):
            d = g.producer.get(i)
            x = raw(i, op) if not native else None
            if x is not None:
                i = x
            elif d is not None and d.op_type == "DequantizeLinear" and d.input[0] in g.consts and not (
                    n.op_type in WEIGHTED and k == 1):
                if i not in values:
                    values[i] = g.const(ov_ir.dequantized(d, g.consts), "value")
                i = values[i]
            ins.append(i)
        if ins == list(n.input):
            return False
        new = h.make_node(n.op_type, ins, list(n.output), n.name, domain=n.domain)
        new.attribute.extend(n.attribute)
        op.nodes.append(new)
        return True

    g.replace(rule)
    return g


def rows(g):
    """Linear layers on [R, C] (Gemm, as quantizers fuse them) as MatMul on [1, R, C]: the compiler takes the rows of a 2-D
    input for a batch."""
    def rule(n, op):
        if n.op_type not in ("Gemm", "MatMul") or len(g.shapes.get(n.input[0], [])) != 2 or g.shapes[n.input[0]][0] == 1:
            return False
        a, weight, x = ov_ir.attrs_of(n), n.input[1], n.input[0]
        d = g.producer.get(weight)
        known = weight in g.consts or d is not None and d.op_type == "DequantizeLinear" and d.input[0] in g.consts
        if not known or len(g.shapes[weight]) != 2 or a.get("transA", 0) or a.get("alpha", 1.0) != 1 or a.get("beta", 1.0) != 1:
            return False
        shape, before = [1] + g.shapes[x], g.producer.get(x)
        if before is not None and before.op_type == "Reshape" and g.shapes[before.input[0]] == shape:
            x = before.input[0]
        else:
            x = op("Reshape", [x, g.const(np.int64(shape), "shape")])
        if a.get("transB", 0):
            weight = op("Transpose", [weight], perm=[1, 0])
        y = op("MatMul", [x, weight])
        if len(n.input) > 2 and n.input[2]:
            y = op("Add", [y, n.input[2]])
        op("Reshape", [y, g.const(np.int64(g.shapes[n.output[0]]), "shape")], n.output[0])
        return True

    g.replace(rule)
    return g


def gelu(g):
    """x * 0.5 * (1 + erf(x / sqrt(2))), in the orders exporters write it, as one Gelu, or before opset 20 as the plain
    formula, which the compiler knows. A quantizer's conversions inside it hide it from the compiler: 1.6 ms each in DeiT."""
    def through(name):
        """Past a Quantize / Dequantize pair."""
        d = g.producer.get(name)
        q = g.producer.get(d.input[0]) if d is not None and d.op_type == "DequantizeLinear" else None
        return through(q.input[0]) if q is not None and q.op_type == "QuantizeLinear" else name

    def close(name, v):
        d, c = g.producer.get(name), g.consts.get(name)
        if c is None and d is not None and d.op_type == "DequantizeLinear" and all(i in g.consts for i in d.input):
            c = ov_ir.dequantized(d, g.consts)
        return c is not None and c.size == 1 and abs(float(c.reshape(())) - v) < 1e-2 * v

    def made_by(name, kind):
        n = g.producer.get(through(name))
        return n if n is not None and n.op_type == kind else None

    def factors(name):
        n = made_by(name, "Mul")
        return factors(n.input[0]) + factors(n.input[1]) if n is not None else [name]

    def rule(n, op):
        if n.op_type != "Mul" or g.types.get(n.output[0]) != 1:
            return False
        fs = factors(n.output[0])
        rest = [f for f in fs if not close(f, 0.5)]
        if len(fs) != 3 or len(rest) != 2:
            return False
        for x, s in (rest, rest[::-1]):
            add = made_by(s, "Add")
            for e, one in (add.input, add.input[::-1]) if add is not None else ():
                erf = made_by(e, "Erf")
                if erf is None or not close(one, 1.0):
                    continue
                div, mul = made_by(erf.input[0], "Div"), made_by(erf.input[0], "Mul")
                d = div if div is not None else mul
                if d is None or through(d.input[0]) != through(x) or not close(d.input[1], 2 ** (0.5 if d is div else -0.5)):
                    continue
                if g.opset >= 20:
                    op("Gelu", [x], n.output[0])
                else:
                    c = [g.const(np.float32(v)) for v in (2 ** 0.5, 1, 0.5)]
                    y = op("Add", [op("Erf", [op("Div", [x, c[0]])]), c[1]])
                    op("Mul", [op("Mul", [x, y]), c[2]], n.output[0])
                return True
        return False

    g.replace(rule)
    return g


def layout(g):
    """Channels-last regions in NCHW. Every tensor of a region gets a channels-first twin; a Transpose writes the original
    where something outside of the region reads it, and is dropped where nothing does."""
    twin = {}

    def rule(n, op):
        a = ov_ir.attrs_of(n)
        x = n.input[0] if n.input else ""
        if n.op_type == "Transpose" and len(g.shapes[x]) == 4:
            if list(a.get("perm", [])) == TO_NHWC:
                twin[n.output[0]] = x
            elif list(a.get("perm", [])) == TO_NCHW and x in twin:
                op("Identity", [twin[x]], n.output[0])
                return True
            return False
        if len(n.output) != 1 or not any(i in twin for i in n.input):
            return False
        out, shape = n.output[0], g.shapes[n.output[0]]

        def first(name):
            """The channels-first form of an input, None when it has none."""
            if name in twin:
                return twin[name]
            if name in g.consts:
                v = g.consts[name]
                return name if not v.ndim else g.const(v.reshape([1] * (4 - v.ndim) + list(v.shape)).transpose(TO_NCHW), "first")
            if len(g.shapes[name]) == 4:
                twin[name] = op("Transpose", [name], perm=TO_NCHW)
                return twin[name]
            return None

        def done(y):
            twin[out] = y
            op("Transpose", [y], out, perm=TO_NHWC)
            return True

        def linear(x, weight, bias):
            k = g.consts[weight].T[:, :, None, None]
            return op("Conv", [first(x), g.const(k, "kernel")] + ([g.const(bias, "bias")] if bias is not None else []))

        if n.op_type in BINARY and len(shape) == 4:
            if n.op_type == "Add":  # a linear layer's bias
                for x, b in (n.input, n.input[::-1]):
                    m = g.producer.get(x)
                    if (b in g.consts and m is not None and m.op_type == "MatMul" and m.input[0] in twin and x in twin
                            and m.input[1] in g.consts and g.consts[m.input[1]].ndim == 2 and g.consts[b].ndim <= 1):
                        return done(linear(m.input[0], m.input[1], np.broadcast_to(g.consts[b], shape[-1:])))
            ins = [first(i) for i in n.input]
            return None not in ins and done(op(n.op_type, ins, **a))
        if n.op_type in UNARY and x in twin and all(i in g.consts or not i for i in n.input[1:]):
            return done(op(n.op_type, [twin[x]] + list(n.input[1:]), **a))
        if n.op_type == "MatMul" and x in twin and n.input[1] in g.consts and g.consts[n.input[1]].ndim == 2:
            return done(linear(x, n.input[1], None))
        if n.op_type in REDUCE and x in twin:
            axes = a.pop("axes", None)
            if axes is None:
                axes = g.consts[n.input[1]].tolist() if len(n.input) > 1 and n.input[1] in g.consts else None
            if axes is None:
                return False
            axes = sorted(TO_NHWC[k % 4] for k in axes)
            old = g.opset < (13 if n.op_type == "ReduceSum" else 18)
            ins = [twin[x]] + ([] if old else [g.const(np.int64(axes), "axes")])
            a.update(dict(axes=axes) if old else {})
            if a.get("keepdims", 1):
                return done(op(n.op_type, ins, **a))
            if axes not in ([2, 3], [1, 2, 3]) and len(axes) < 3:
                return False  # what is left may be in another order than the original's
            op(n.op_type, ins, out, **a)
            return True
        return False

    def ordered(n, op):
        """LayerNorm stays as it is, and its twin comes after it."""
        a = ov_ir.attrs_of(n)
        if n.op_type == "LayerNormalization" and n.input[0] in twin and a.get("axis", -1) in (-1, 3) and len(
                [o for o in n.output if o]) == 1:
            op("LayerNormalization", list(n.input), n.output[0], **a)
            twin[n.output[0]] = op("Transpose", [n.output[0]], perm=TO_NCHW)
            return True
        return rule(n, op)

    g.replace(ordered)
    return g


def scale_of(peak, limit=100):
    """The power of two that brings a `peak` under `limit`, 1 at most: the squares of values above 256 overflow in fp16
    (EdgeNeXt has a LayerNorm of 1151), and those below 0.01 vanish, so no one scale does for all."""
    return 1.0 if not peak > limit else 2.0 ** np.floor(np.log2(limit / peak))


def squared(g):
    """The tensors that `norms` and `reductions` square."""
    return sorted({n.input[0] for n in g.nodes if n.op_type in ("LayerNormalization", "ReduceL2") and n.input[0] not in g.consts
                   and len(g.shapes[n.input[0]]) == 4})


def norms(g, channels=None, scales={}):
    """LayerNorm between the two Transposes of a map as operators of the DPU. `channels`: the widths to rewrite; `scales`
    {input: factor} for inputs whose squares fp16 does not hold."""
    def rule(n, op):
        if n.op_type != "Transpose" or list(ov_ir.attrs_of(n).get("perm", [])) != TO_NCHW:
            return False
        norm = g.producer.get(n.input[0])
        if norm is None or norm.op_type != "LayerNormalization":
            return False
        a, before = ov_ir.attrs_of(norm), g.producer.get(norm.input[0])
        if before is None or before.op_type != "Transpose" or list(ov_ir.attrs_of(before)["perm"]) != TO_NHWC:
            return False
        if a.get("axis", -1) not in (-1, 3) or any(i and i not in g.consts for i in norm.input[1:]):
            return False
        _, c, hh, ww = g.shapes[before.input[0]]
        if (c > NORM_CHANNELS if channels is None else c not in channels) or hh * ww == 1:
            return False
        f = np.float32
        s = scales.get(norm.input[0], 1.0)  # the quotient is the same
        eps = a.get("epsilon", 1e-5) if s == 1 else max(a.get("epsilon", 1e-5) * s ** 2, 6.2e-5)
        d = op("Conv", [before.input[0], g.const((s * (np.eye(c) - 1 / c)).astype(f)[:, :, None, None], "center")])
        v = op("Conv", [op("Mul", [d, d]), g.const(np.full((1, c, 1, 1), 1 / c, f), "mean")])
        v = op("Div", [g.const(f(1)), op("Sqrt", [op("Add", [v, g.const(f(eps))])])])
        v = op("Conv", [v, g.const(np.ones((c, 1, 1, 1), f), "ones")])
        y = op("Mul", [d, v])
        for kind, name in zip(("Mul", "Add"), norm.input[1:]):
            if name:
                y = op(kind, [y, g.const(g.consts[name].reshape(1, -1, 1, 1), "norm")])
        op("Identity", [y], n.output[0])
        return True

    g.replace(rule)
    return g


def windows(n):
    """Averaging windows, KERNEL at most, whose product is n, or None."""
    out = []
    while n > 1:
        k = next((k for k in range(KERNEL, 1, -1) if n % k == 0), None)
        if k is None:
            return None
        out.append(k)
        n //= k
    return out


def reductions(g, scales={}):
    """ReduceL2 over a map's pixels: sqrt of strided depthwise averages of the squares, times sqrt(pixels)."""
    def rule(n, op):
        if n.op_type != "ReduceL2":
            return False
        a, x = ov_ir.attrs_of(n), n.input[0]
        axes = a.get("axes") or (g.consts[n.input[1]].tolist() if len(n.input) > 1 and n.input[1] in g.consts else [])
        shape = g.shapes[x]
        if len(shape) != 4 or sorted(k % 4 for k in axes) != [2, 3] or not a.get("keepdims", 1):
            return False
        rows, cols = windows(shape[2]), windows(shape[3])
        if rows is None or cols is None or shape[2] * shape[3] == 1:
            return False
        size = max(len(rows), len(cols))
        s, c = scales.get(x, 1.0), shape[1]
        y = op("Mul", [x if s == 1 else op("Mul", [x, g.const(np.float32(s ** 2))]), x])
        for r, k in zip(rows + [1] * (size - len(rows)), cols + [1] * (size - len(cols))):
            y = op("Conv", [y, g.const(np.full((c, 1, r, k), 1 / (r * k), np.float32), "average")], group=c, strides=[r, k])
        op("Mul", [op("Sqrt", [y]), g.const(np.float32(np.sqrt(shape[2] * shape[3]) / s))], n.output[0])
        return True

    g.replace(rule)
    return g


def made(name):
    return name.split("_")[0] in ("center", "mean", "ones", "average")


def int8_weights(g, smallest=4096):
    """Weights of `smallest` values or more in int8, symmetric, one scale an output channel. A depthwise convolution's stay as
    they are unless its input is quantized: they gain nothing alone."""
    done = {}
    if g.opset < 13:
        return g

    def rule(n, op):
        if n.op_type not in ("Conv", "MatMul", "Gemm") or n.input[1] not in g.consts or made(n.input[1]):
            return False
        a, w = ov_ir.attrs_of(n), g.consts[n.input[1]]
        source = g.producer.get(n.input[0])
        if w.dtype != np.float32 or w.size < smallest or w.ndim < 2:
            return False
        if n.op_type == "Conv" and a.get("group", 1) > 1 and (source is None or source.op_type != "DequantizeLinear"):
            return False
        axis = 0 if n.op_type == "Conv" or a.get("transB", 0) else w.ndim - 1
        key = (n.input[1], axis)
        if key not in done:
            rest = tuple(k for k in range(w.ndim) if k != axis)
            s = np.maximum(np.abs(w).max(rest), 1e-12) / np.float32(127)
            along = [-1 if k == axis else 1 for k in range(w.ndim)]
            q = np.rint(w / s.reshape(along)).clip(-127, 127).astype(np.int8)
            done[key] = op("DequantizeLinear", [g.const(q, "int8"), g.const(s, "scale")], axis=axis)
        op(n.op_type, [n.input[0], done[key]] + list(n.input[2:]), n.output[0], **a)
        return True

    g.replace(rule)
    return g


def weighted(g, n):
    """A convolution or linear layer with weights of the model's own."""
    return n.op_type in ("Conv", "MatMul", "Gemm") and n.input[1] in g.consts and not made(n.input[1]) and len(
        g.shapes[n.input[1]]) >= 2


def groups(g):
    """{key: [tensors]} of the inputs of convolutions and linear layers that could be uint8, the like ones together: (the
    kind of layer, the producing operator, shape)."""
    out = {}
    for n in g.nodes:
        x = n.input[0] if n.input else ""
        if weighted(g, n) and x in g.producer and g.types.get(x) == 1:
            if g.producer[x].op_type == "DequantizeLinear":
                continue
            group = ov_ir.attrs_of(n).get("group", 1)
            source, k = g.producer[x], g.shapes[n.input[1]]
            while source.op_type == "Identity" and source.input[0] in g.producer:
                source = g.producer[source.input[0]]
            kind = "linear" if n.op_type != "Conv" else (
                "depthwise" if group > 1 and group == g.shapes[x][1] else "conv%d" % k[2])
            key = (kind, source.op_type,
                   "x".join(map(str, g.shapes[x][1:])))
            out.setdefault(key, [])
            if x not in out[key]:
                out[key].append(x)
    return out


def uint8_inputs(g, ranges, keys):
    """The inputs in the groups `keys` through uint8, by `ranges` {tensor: (low, high)}."""
    chosen = {x for k in keys for x in groups(g)[k]}
    done = {}

    def rule(n, op):
        if not n.input or n.input[0] not in chosen or not weighted(g, n):
            return False
        x = n.input[0]
        if x not in done:
            lo, hi = min(ranges[x][0], 0.0), max(ranges[x][1], 1e-3)
            s = (hi - lo) / 255
            qp = [g.const(np.float32(s)), g.const(np.uint8(np.clip(round(-lo / s), 0, 255)))]
            done[x] = op("DequantizeLinear", [op("QuantizeLinear", [x] + qp)] + qp)
        op(n.op_type, [done[x]] + list(n.input[1:]), n.output[0], **ov_ir.attrs_of(n))
        return True

    g.replace(rule)
    return g


def drift(g, q):
    """(model, {layer's output: the model's output}): what each layer of `g` that `q` quantizes gives less what it gives
    quantized, the mean of each channel. The quantized layers read the float inputs, so one's drift is its own."""
    m = onnx.ModelProto()
    m.CopyFrom(g.model)
    have = {i.name for i in list(m.graph.initializer) + list(m.graph.input)} | {o for n in m.graph.node for o in n.output}
    twins, found = {n.output[0]: n for n in q.nodes}, {}

    def bring(name):
        if name in have or not name:
            return
        have.add(name)
        if name in q.consts:
            m.graph.initializer.append(numpy_helper.from_array(q.consts[name], name))
            return
        for i in q.producer[name].input:
            bring(i)
        m.graph.node.append(q.producer[name])

    for n in g.nodes:
        out = n.output[0]
        if not weighted(g, n) or out not in twins or list(twins[out].input) == list(n.input):
            continue
        for i in twins[out].input:
            bring(i)
        twin = onnx.NodeProto()
        twin.CopyFrom(twins[out])
        twin.name, twin.output[0] = "", out + "/quantized"
        rank = len(g.shapes[out])
        channel = 1 if n.op_type == "Conv" else rank - 1
        # as a transposed matrix's product with ones: ReduceMean's axes moved from an attribute to an input at opset 18
        flat = [h.make_node("Sub", [out, out + "/quantized"], [out + "/difference"]),
                h.make_node("Transpose", [out + "/difference"], [out + "/turned"],
                            perm=[channel] + [k for k in range(rank) if k != channel]),
                h.make_node("Flatten", [out + "/turned"], [out + "/flat"], axis=1),
                h.make_node("MatMul", [out + "/flat", out + "/share"], [out + "/drift"])]
        size = int(np.prod(g.shapes[out])) // g.shapes[out][channel]
        m.graph.initializer.append(numpy_helper.from_array(np.full(size, 1 / size, np.float32), out + "/share"))
        m.graph.node.extend([twin] + flat)
        found[out] = out + "/drift"
    del m.graph.output[:]
    m.graph.output.extend(h.make_tensor_value_info(d, 1, None) for d in found.values())
    return m, found


def rebias(g, shifts):
    """Add `shifts` {layer's output: a value a channel} to the layers' biases. A MatMul with no Add of a constant after it is
    left alone: an operator more could cost more than quantizing gains."""
    after = {}
    for n in g.nodes:
        if n.op_type == "MatMul" and n.output[0] in shifts and len(g.users.get(n.output[0], [])) == 1:
            add = g.users[n.output[0]][0]
            other = [i for i in add.input if i != n.output[0]]
            if add.op_type == "Add" and len(other) == 1 and other[0] in g.consts and n.output[0] not in g.results:
                after[add.output[0]] = n.output[0], other[0]

    def rule(n, op):
        out = n.output[0]
        if out in after:
            x, bias = after[out]
            op("Add", [x, g.const(g.consts[bias] + shifts[x].astype(np.float32), "bias")], out)
            return True
        if out not in shifts or n.op_type not in ("Conv", "Gemm"):
            return False
        a, d = ov_ir.attrs_of(n), shifts[out].astype(np.float32)
        bias = n.input[2] if len(n.input) > 2 else ""
        if bias and bias not in g.consts or a.get("beta", 1.0) != 1:
            return False
        op(n.op_type, list(n.input[:2]) + [g.const(g.consts[bias] + d if bias else d, "bias")], out, **a)
        return True

    g.replace(rule)
    return g


def rewrite(model, channels=None, dims=None, scales=None):
    """The Graph after the rewrites that need no measurements on the device. `scales(graph, tensors)` gives {tensor: factor}
    for the tensors that get squared; without it they are squared as they are."""
    g = Graph(model, dims)
    rows(g)
    gelu(g)
    layout(g)
    names = squared(g)
    found = scales(g, names) if scales and names else {}
    norms(g, channels, found)
    reductions(g, found)
    return g
