#!/usr/bin/env python3
"""A corpus of small ONNX models for the fusion policy (scripts/uopgen/mlgo_train.rb --onnx, docs/notes/uop-mlgo.md): the
building blocks of real networks written the way exporters write them, in operators that nfcuop reads (hir): decomposed GELU,
LayerNorm, RMSNorm and Softmax, SwiGLU, Mish, a recurrent cell, attention, residual MLP and conv blocks. Their shared
subexpressions (x - mean, exp(x - max), the pre-activation of a gate) are what the policy decides about.
usage: mlgo_models.py DIR [--count N]    writes DIR/<family>-<k>.onnx, sizes drawn from a seeded generator"""
import os, sys
import numpy as np
import onnx
from onnx import TensorProto as TP, helper as h, numpy_helper as nh

F32 = np.float32


class B:
    """A graph under construction: each method appends a node and returns the name of its output."""

    def __init__(self, rng):
        self.rng, self.nodes, self.inits, self.inputs, self.n = rng, [], [], [], 0

    def name(self, p="v"):
        self.n += 1
        return "%s%d" % (p, self.n)

    def inp(self, shape):
        name = self.name("x")
        self.inputs.append(h.make_tensor_value_info(name, TP.FLOAT, list(shape)))
        return name

    def w(self, *shape, scale=0.3):
        name = self.name("w")
        self.inits.append(nh.from_array(self.rng.uniform(-scale, scale, shape).astype(F32), name))
        return name

    def c(self, value, dtype=F32):
        name = self.name("c")
        self.inits.append(nh.from_array(np.array(value, dtype=dtype), name))
        return name

    def op(self, kind, *ins, **attrs):
        out = self.name()
        self.nodes.append(h.make_node(kind, list(ins), [out], **attrs))
        return out

    # elementwise helpers
    def add(self, a, b): return self.op("Add", a, b)
    def sub(self, a, b): return self.op("Sub", a, b)
    def mul(self, a, b): return self.op("Mul", a, b)
    def div(self, a, b): return self.op("Div", a, b)
    def sqrt(self, a): return self.op("Sqrt", a)
    def exp(self, a): return self.op("Exp", a)
    def tanh(self, a): return self.op("Tanh", a)
    def sig(self, a): return self.op("Sigmoid", a)
    def erf(self, a): return self.op("Erf", a)
    def matmul(self, a, b): return self.op("MatMul", a, b)
    def mean(self, a, axis=-1): return self.op("ReduceMean", a, axes=[axis], keepdims=1)
    def rmax(self, a, axis=-1): return self.op("ReduceMax", a, axes=[axis], keepdims=1)
    def rsum(self, a, axis=-1): return self.op("ReduceSum", a, self.c([axis], np.int64), keepdims=1)

    def gelu(self, x):
        t = self.mul(x, self.c(0.7071067811865476))
        return self.mul(self.mul(x, self.c(0.5)), self.add(self.erf(t), self.c(1.0)))

    def softmax(self, x):
        e = self.exp(self.sub(x, self.rmax(x)))
        return self.div(e, self.rsum(e))

    def layernorm(self, x, d):
        xc = self.sub(x, self.mean(x))
        var = self.mean(self.mul(xc, xc))
        y = self.div(xc, self.sqrt(self.add(var, self.c(1e-5))))
        return self.add(self.mul(y, self.w(d, scale=1.0)), self.w(d))

    def rmsnorm(self, x, d):
        ms = self.mean(self.mul(x, x))
        return self.mul(self.mul(x, self.div(self.c(1.0), self.sqrt(self.add(ms, self.c(1e-6))))), self.w(d, scale=1.0))

    def linear(self, x, i, o): return self.add(self.matmul(x, self.w(i, o)), self.w(o))

    def model(self, outputs):
        outs = [h.make_tensor_value_info(o, TP.FLOAT, None) for o in outputs]
        g = h.make_graph(self.nodes, "g", self.inputs, outs, self.inits)
        m = h.make_model(g, opset_imports=[h.make_opsetid("", 17)])
        m.ir_version = 8
        return m


def pick(rng, xs): return xs[rng.randint(len(xs))]


def mlp_gelu(b, rng):
    n, d = pick(rng, [1, 4, 16]), pick(rng, [16, 32, 64])
    x = b.inp([n, d])
    y = b.add(b.linear(b.gelu(b.linear(x, d, 2 * d)), 2 * d, d), x)
    return [y]


def ln_block(b, rng):
    n, d = pick(rng, [4, 16, 32]), pick(rng, [16, 32, 64])
    x = b.inp([n, d])
    return [b.layernorm(b.add(b.linear(b.layernorm(x, d), d, d), x), d)]


def rms_block(b, rng):
    n, d = pick(rng, [4, 16]), pick(rng, [32, 64])
    x = b.inp([n, d])
    return [b.add(x, b.linear(b.rmsnorm(x, d), d, d))]


def softmax_head(b, rng):
    n, d = pick(rng, [4, 16, 32]), pick(rng, [16, 64, 128])
    return [b.softmax(b.linear(b.inp([n, d]), d, d))]


def attention(b, rng):
    n, d = pick(rng, [4, 8, 16]), pick(rng, [16, 32])
    x = b.inp([n, d])
    q, k, v = b.linear(x, d, d), b.linear(x, d, d), b.linear(x, d, d)
    s = b.mul(b.matmul(q, b.op("Transpose", k, perm=[1, 0])), b.c(1.0 / np.sqrt(d)))
    return [b.add(b.matmul(b.softmax(s), v), x)]


def swiglu(b, rng):
    n, d = pick(rng, [4, 16]), pick(rng, [16, 32])
    x = b.inp([n, d])
    g = b.linear(x, d, 2 * d)
    return [b.linear(b.mul(b.mul(g, b.sig(g)), b.linear(x, d, 2 * d)), 2 * d, d)]


def mish(b, rng):
    n, d = pick(rng, [4, 16, 64]), pick(rng, [16, 64])
    x = b.linear(b.inp([n, d]), d, d)
    sp = b.op("Log", b.add(b.exp(x), b.c(1.0)))
    return [b.mul(x, b.tanh(sp))]


def gru_cell(b, rng):
    n, d = pick(rng, [1, 4, 16]), pick(rng, [16, 32])
    x, hs = b.inp([n, d]), b.inp([n, d])
    z = b.sig(b.add(b.linear(x, d, d), b.matmul(hs, b.w(d, d))))
    r = b.sig(b.add(b.linear(x, d, d), b.matmul(hs, b.w(d, d))))
    c = b.tanh(b.add(b.linear(x, d, d), b.mul(r, b.matmul(hs, b.w(d, d)))))
    return [b.add(b.mul(b.sub(b.c(1.0), z), c), b.mul(z, hs))]


def lstm_cell(b, rng):
    n, d = pick(rng, [1, 4, 16]), pick(rng, [16, 32])
    x, hs, cs = b.inp([n, d]), b.inp([n, d]), b.inp([n, d])
    gate = lambda f: f(b.add(b.linear(x, d, d), b.matmul(hs, b.w(d, d))))
    i, f, g, o = gate(b.sig), gate(b.sig), gate(b.tanh), gate(b.sig)
    c2 = b.add(b.mul(f, cs), b.mul(i, g))
    return [b.mul(o, b.tanh(c2)), c2]


def conv_res(b, rng):
    c, s = pick(rng, [4, 8]), pick(rng, [8, 12])
    x = b.inp([1, c, s, s])
    y = b.op("Relu", b.op("Conv", x, b.w(c, c, 3, 3), b.w(c), pads=[1, 1, 1, 1]))
    y = b.op("Conv", y, b.w(c, c, 3, 3), b.w(c), pads=[1, 1, 1, 1])
    return [b.op("Relu", b.add(y, x))]


def poly(b, rng):
    n, d = pick(rng, [4, 64]), pick(rng, [16, 64])
    x = b.inp([n, d])
    t = b.mul(x, x)
    acc = b.c(0.1)
    for k in range(pick(rng, [3, 5, 7])):   # Horner: t shared by every step
        acc = b.add(b.mul(acc, t), b.c(0.1 * (k + 2)))
    return [b.mul(acc, b.tanh(x)), b.sub(acc, t)]


def clip_norm(b, rng):
    n, d = pick(rng, [4, 16]), pick(rng, [32, 128])
    x = b.inp([n, d])
    e = b.exp(b.sub(x, b.rmax(x)))
    s = b.add(b.rsum(e), b.c(1e-6))
    return [b.div(e, s), b.div(b.mul(e, e), s)]


FAMILIES = [mlp_gelu, ln_block, rms_block, softmax_head, attention, swiglu, mish, gru_cell, lstm_cell, conv_res, poly, clip_norm]

if __name__ == "__main__":
    args = sys.argv[1:]
    count = 5
    if "--count" in args:
        i = args.index("--count"); count = int(args[i + 1]); del args[i:i + 2]
    out = args[0]
    os.makedirs(out, exist_ok=True)
    for fam in FAMILIES:
        for k in range(count):
            rng = np.random.RandomState(1000 * FAMILIES.index(fam) + k)
            b = B(rng)
            m = b.model(fam(b, rng))
            m = onnx.shape_inference.infer_shapes(m)
            onnx.checker.check_model(m)
            onnx.save(m, os.path.join(out, "%s-%d.onnx" % (fam.__name__, k)))
    print("mlgo_models: %d models in %s" % (len(FAMILIES) * count, out))
