"""Looped ConvNeXt V2 (arXiv 2612.37755) checkpoints to ONNX for the Intel NPU.

Each stage has d distinct ConvNeXt V2 blocks and applies them r times with the same weights. A checkpoint is a folder of
https://huggingface.co/Looped-ConvNeXt/Recognition: config.json and model.safetensors (read here with numpy alone).
The loops are unrolled; a block's passes share their initializers. `plain` writes the blocks as PyTorch's exporter does;
the default form computes the same function in NCHW, with 1x1 convolutions for the linear layers and GRN's norm as
depthwise averages (README.md has what each choice gains).
"""
import json
import os
import struct

import numpy as np
import onnx
from onnx import TensorProto as T
from onnx import helper as h
from onnx import numpy_helper

EPS = 1e-6
DPU_NORM = (96, 192)  # block widths whose LayerNorm runs on the DPU; the wider ones lose too much in fp16
U8_GRN = (384,)  # block widths whose GRN output is worth quantizing
FREEZE = (96, 192)  # block widths whose GRN may be frozen: a constant for its Nx; the wider stages lose too much accuracy
U8_NORM = (192, 384)  # block widths whose LayerNorm output is worth quantizing
POOLS = {56: (8, 7), 28: (7, 4), 14: (7, 2), 7: (7,)}  # the mean over an n x n map as strided averages, 8 x 8 at most


def load(folder):
    """(stage depths, stage repeats, {name: float32 array})"""
    with open(os.path.join(folder, "config.json")) as f:
        cfg = json.load(f)["model_config"]
    if cfg.get("convnext_version") != 2 or cfg.get("midloop"):
        raise NotImplementedError("only ConvNeXt V2 stages looped as a whole")
    with open(os.path.join(folder, "model.safetensors"), "rb") as f:
        n = struct.unpack("<Q", f.read(8))[0]
        head, data = json.loads(f.read(n)), f.read()
    w = {}
    for k, v in head.items():
        if k != "__metadata__":
            if v["dtype"] != "F32":
                raise NotImplementedError(v["dtype"])
            a, b = v["data_offsets"]
            w[k] = np.frombuffer(data[a:b], np.float32).reshape(v["shape"])
    return cfg["stage_depths"], cfg["stage_repeats"], w


def load_distilled(path):
    """(weights, frozen, scales) of a file of distil.py"""
    with np.load(path) as z:
        return tuple({k[2:]: z[k] for k in z.files if k.startswith(c)} for c in ("w:", "n:", "s:"))


class Builder:
    """plain: as PyTorch exports it. int8: weights of the convolutions in int8, one scale an output channel. frozen: from
    freeze(), constants for the Nx of some GRNs. scales: from distil.py, constants for the 1 / sigma of some LayerNorms, by
    the name of their block's GRN. ranges: from calibrate(), the depthwise convolutions' inputs, and the outputs of U8_NORM's
    LayerNorms, U8_GRN's GRNs and the GELUs before frozen GRNs, in uint8. probe, nx: dicts that get {range name: tensor} and
    {GRN's name: its Nx} instead."""

    def __init__(self, plain=False, int8=False, ranges=None, probe=None, frozen=None, nx=None, scales=None):
        self.plain, self.int8, self.ranges, self.probe = plain, int8, ranges, probe
        self.frozen, self.nx, self.scales = frozen or {}, nx, scales or {}
        self.nodes, self.inits, self.n, self.turn = [], {}, 0, 0  # turn: the pass being written

    def const(self, name, a):
        self.inits.setdefault(name, np.asarray(a))
        return name

    def op(self, kind, inputs, **attrs):
        self.n += 1
        out = "%s_%d" % (kind.lower(), self.n)
        self.nodes.append(h.make_node(kind, inputs, [out], **attrs))
        return out

    def f(self, v):
        return self.const("c_%r" % v, np.float32(v))

    def axes(self, *v):
        return self.const("ax_" + "_".join(map(str, v)).replace("-", "m"), np.array(v, np.int64))

    def layernorm(self, x, name, w, size=0):
        """Over the channels of NCHW."""
        c = len(w[name + ".weight"])
        if size and c in DPU_NORM:  # as DPU operators; only 1 / sqrt of a one-channel map is left to SHAVE
            d = self.op("Conv", [x, self.const("center%d" % c, (np.eye(c) - 1 / c).astype(np.float32)[:, :, None, None])])
            v = self.op("Conv", [self.op("Mul", [d, d]), self.const("mean%d" % c, np.full((1, c, 1, 1), 1 / c, np.float32))])
            v = self.op("Div", [self.f(1.0), self.op("Sqrt", [self.op("Add", [v, self.f(EPS)])])])
            v = self.op("Conv", [v, self.const("ones%d" % c, np.ones((c, 1, 1, 1), np.float32))])  # to c channels
            a, b = (self.const(name + k + "4", w[name + k].reshape(1, -1, 1, 1)) for k in (".weight", ".bias"))
            return self.op("Add", [self.op("Mul", [self.op("Mul", [d, v]), a]), b])
        y = self.op("Transpose", [x], perm=[0, 2, 3, 1])
        y = self.op("LayerNormalization", [y] + [self.const(name + s, w[name + s]) for s in (".weight", ".bias")],
                    axis=-1, epsilon=EPS)
        return self.op("Transpose", [y], perm=[0, 3, 1, 2])

    def conv(self, x, name, w, **attrs):
        """A convolution, or a linear layer as a 1x1 one."""
        k = w[name + ".weight"]
        k = k[:, :, None, None] if k.ndim == 2 else k
        depthwise = attrs.get("group", 1) > 1
        if self.int8 and (not depthwise or self.ranges):
            f = name + ".dq"
            if name + ".q" not in self.inits:  # once for all passes
                s = np.maximum(np.abs(k).reshape(len(k), -1).max(1), 1e-12) / np.float32(127)
                q = np.rint(k / s.reshape(-1, 1, 1, 1)).clip(-127, 127).astype(np.int8)
                self.nodes.append(h.make_node("DequantizeLinear", [self.const(name + ".q", q), self.const(name + ".s", s)],
                                              [f], axis=0))
        else:
            f = self.const(name + ".weight", k)
        return self.op("Conv", [x, f, self.const(name + ".bias", w[name + ".bias"])], **attrs)

    def quantized(self, x, key):
        """x through uint8, by the range calibrated for this pass."""
        key = "%s@%d" % (key, self.turn)
        if self.probe is not None:
            self.probe[key] = x
        if not self.ranges:
            return x
        lo, hi = min(self.ranges[key][0], 0.0), max(self.ranges[key][1], 1e-3)
        s = (hi - lo) / 255
        qp = [self.const("qs_" + key, np.float32(s)), self.const("qz_" + key, np.uint8(np.clip(round(-lo / s), 0, 255)))]
        return self.op("DequantizeLinear", [self.op("QuantizeLinear", [x] + qp)] + qp)

    def block(self, x, p, w, size):
        """One ConvNeXt V2 block on [1, C, size, size]."""
        c, _, k, _ = w[p + "dwconv.weight"].shape
        y = self.conv(self.quantized(x, p + "in"), p + "dwconv", w, group=c, pads=[k // 2] * 4)
        if self.plain:
            return self.op("Add", [x, self.plain_tail(y, p, w)])
        key = "%sgrn@%d" % (p, self.turn)
        if key in self.scales:  # LayerNorm with a constant 1 / sigma: all of it inside pwconv1
            k, name = w[p + "pwconv1.weight"], "%spwconv1@%d" % (p, self.turn)
            m = k * (w[p + "norm.weight"] * self.scales[key])
            y = self.conv(self.quantized(y, p + "norm"), name, {
                name + ".weight": m - m.mean(1, keepdims=True), name + ".bias": w[p + "pwconv1.bias"] + k @ w[p + "norm.bias"]})
        else:
            y = self.layernorm(y, p + "norm", w, size)
            if c in U8_NORM:
                y = self.quantized(y, p + "norm")
            y = self.conv(y, p + "pwconv1", w)
        y = self.op("Gelu", [y])
        if key in self.frozen:  # GRN with a constant Nx: y * (1 + gamma * Nx) + beta, inside pwconv2
            scale = 1 + w[p + "grn.gamma"].reshape(-1) * self.frozen[key]
            k, name = w[p + "pwconv2.weight"], "%spwconv2@%d" % (p, self.turn)
            bias = w[p + "pwconv2.bias"] + k @ w[p + "grn.beta"].reshape(-1)
            y = self.conv(self.quantized(y, p + "gelu"), name, {name + ".weight": k * scale, name + ".bias": bias})
            return self.op("Add", [x, y])
        # GRN: y + gamma * y * Nx + beta. Nx, a ratio of norms, is the same for root mean squares as for root sums.
        g = self.op("Mul", [y, y])
        for a in POOLS[size]:
            f = self.const("avg%d_%d" % (a, 4 * c), np.full((4 * c, 1, a, a), 1 / a ** 2, np.float32))
            g = self.op("Conv", [g, f], group=4 * c, strides=[a, a])
        g = self.op("Sqrt", [g])
        nx = self.op("Div", [g, self.op("Add", [self.op("ReduceMean", [g, self.axes(1)], keepdims=1), self.f(EPS)])])
        if self.nx is not None:
            self.nx[key] = nx
        gamma, beta = (self.const(p + s, w[p + s].reshape(1, -1, 1, 1)) for s in ("grn.gamma", "grn.beta"))
        y = self.op("Mul", [y, self.op("Add", [self.op("Mul", [nx, gamma]), self.f(1.0)])])
        y = self.op("Add", [y, beta])
        if c in U8_GRN:
            y = self.quantized(y, p + "grn")
        return self.op("Add", [x, self.conv(y, p + "pwconv2", w)])

    def plain_tail(self, y, p, w):
        def linear(y, name):
            y = self.op("MatMul", [y, self.const(p + name + ".weight.T", w[p + name + ".weight"].T)])
            return self.op("Add", [y, self.const(p + name + ".bias", w[p + name + ".bias"])])

        gamma, beta = (self.const(p + s, w[p + s]) for s in ("grn.gamma", "grn.beta"))
        y = self.op("Transpose", [y], perm=[0, 2, 3, 1])
        y = self.op("LayerNormalization", [y] + [self.const(p + s, w[p + s]) for s in ("norm.weight", "norm.bias")],
                    axis=-1, epsilon=EPS)
        y = self.op("Gelu", [linear(y, "pwconv1")])
        g = self.op("ReduceL2", [y, self.axes(1, 2)], keepdims=1)
        nx = self.op("Div", [g, self.op("Add", [self.op("ReduceMean", [g, self.axes(-1)], keepdims=1), self.f(EPS)])])
        y = self.op("Add", [self.op("Add", [self.op("Mul", [gamma, self.op("Mul", [y, nx])]), beta]), y])
        return self.op("Transpose", [linear(y, "pwconv2")], perm=[0, 3, 1, 2])


def classifier(depths, repeats, w, size=224, **form):
    """The ONNX model: image [1, 3, size, size] (normalized) to logits [1, classes, 1, 1]."""
    b = Builder(**form)
    x = b.layernorm(b.conv("image", "stem.0", w, strides=[4, 4]), "stem.1", w)
    for s, (d, r) in enumerate(zip(depths, repeats)):
        if not d * r:  # LC-A and LC-F have no last stage
            continue
        if s:
            p = "features.%d." % (2 * s - 1)
            x = b.conv(b.layernorm(x, p + "0", w), p + "1", w, strides=[2, 2])
        for b.turn in range(r):
            for i in range(d):
                x = b.block(x, "features.%d.stage.%d." % (2 * s, i), w, size // (4 << s))
    x = b.op("ReduceMean", [x, b.axes(2, 3)], keepdims=1)
    x = b.conv(b.layernorm(x, "head_norm", w), "head", w)
    b.nodes.append(h.make_node("Identity", [x], ["logits"]))
    g = h.make_graph(b.nodes, "looped_convnext", [h.make_tensor_value_info("image", T.FLOAT, [1, 3, size, size])],
                     [h.make_tensor_value_info("logits", T.FLOAT, [1, len(w["head.bias"]), 1, 1])],
                     [numpy_helper.from_array(np.ascontiguousarray(a), k) for k, a in b.inits.items()])
    m = h.make_model(g, opset_imports=[h.make_opsetid("", 20)])
    m.ir_version = 9
    onnx.checker.check_model(m)
    return m


def outputs(model, names, images):
    """Runs `model`; yields {key: array} an image for `names`, {key: tensor}."""
    import onnxruntime as ort

    model.graph.output.extend(h.make_tensor_value_info(t, T.FLOAT, None) for t in names.values())
    sess = ort.InferenceSession(model.SerializeToString(), providers=["CPUExecutionProvider"])
    for x in images:
        yield dict(zip(names, sess.run(list(names.values()), {"image": x})))


def calibrate(depths, repeats, w, images, percentile=99.99, frozen=None, scales=None):
    """{range name: (low, high)} of the quantized activations over `images` (normalized [1, 3, H, W]), for each
    pass of a block its own: the activations drift from pass to pass."""
    probe = {}
    m = classifier(depths, repeats, w, size=images[0].shape[-1], probe=probe, frozen=frozen, scales=scales)
    seen = [{k: np.percentile(y, [100 - percentile, percentile]) for k, y in out.items()} for out in outputs(m, probe, images)]
    return {k: (float(min(v[k][0] for v in seen)), float(max(v[k][1] for v in seen))) for k in probe}


def freeze(depths, repeats, w, images, keep=()):
    """{GRN's name: its mean Nx over `images`} for the GRNs of FREEZE's widths but those of `keep` ("0.0@3": features.0,
    block 0, pass 3). The images should cover all the classes."""
    nx = {}
    m = classifier(depths, repeats, w, size=images[0].shape[-1], nx=nx)
    short = {k.replace("features.", "").replace("stage.", "").replace(".grn", ""): k for k in nx}
    kept = {short[k] for k in keep}
    nx = {k: v for k, v in nx.items() if k not in kept and len(w[k.split("@")[0] + ".beta"].reshape(-1)) // 4 in FREEZE}
    total = {k: 0.0 for k in nx}
    for out in outputs(m, nx, images):
        for k, v in out.items():
            total[k] = total[k] + v.reshape(-1).astype(np.float64)
    return {k: (v / len(images)).astype(np.float32) for k, v in total.items()}
