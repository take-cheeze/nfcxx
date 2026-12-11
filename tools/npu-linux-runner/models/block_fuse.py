"""Fold a ResNet bottleneck's downsample branch into its last conv (int8 QDQ models).

A downsample block ends in Add(conv3(h), downsample(x)) (then Relu, folded into the Add's quantization). Both are
1x1 convs, so the sum is one 1x1 conv over Concat(h, x) with the two weight matrices side by side: the same MACs, but
no elementwise Add on the DPU and one 256-channel tensor fewer to keep on chip (or spill) until the Add. A stride-2
downsample reads x at every second row and column (a Slice with steps 2).

Quantization: Concat needs one scale for both inputs, so h's and x's quantization (their QuantizeLinear and
DequantizeLinear) both take the larger of the two scales (zero points must agree); x's producer then requantizes
when x has other consumers. The merged weights are requantized per output channel; the bias is the sum. The result is
therefore close to, not equal to, the original: check accuracy (eval_imagenette.py).

Usage:
  python block_fuse.py MODEL.onnx OUT.onnx [--blocks layer1.0,layer2.0,...] [--check]
"""
import argparse

import numpy as np
import onnx
from onnx import helper, numpy_helper


class Graph:
    def __init__(self, m):
        self.m, self.g = m, m.graph
        self.init = {i.name: i for i in self.g.initializer}
        self.refresh()

    def refresh(self):
        self.prod = {o: n for n in self.g.node for o in n.output}
        self.cons = {}
        for n in self.g.node:
            for i in n.input:
                self.cons.setdefault(i, []).append(n)

    def arr(self, name):
        return numpy_helper.to_array(self.init[name])

    def put(self, name, value):
        t = numpy_helper.from_array(np.ascontiguousarray(value), name)
        if name in self.init:
            self.init[name].CopyFrom(t)
        else:
            self.g.initializer.append(t)
            self.init[name] = self.g.initializer[-1]

    def real_weight(self, conv):
        """(float weights, float bias) of a Conv whose weight and bias come through DequantizeLinear."""
        out = []
        for name in conv.input[1:3]:
            dq = self.prod[name]
            q, s = self.arr(dq.input[0]).astype(np.float64), self.arr(dq.input[1]).astype(np.float64)
            zp = self.arr(dq.input[2]).astype(np.float64) if len(dq.input) > 2 and dq.input[2] else 0
            shape = (-1,) + (1,) * (q.ndim - 1)
            out.append((q - np.reshape(zp, shape) if np.ndim(zp) else q - zp) * np.reshape(s, shape))
        return out

    def qdq_of(self, dq_out):
        """The (QuantizeLinear, DequantizeLinear) pair that produces tensor `dq_out`."""
        dq = self.prod[dq_out]
        assert dq.op_type == "DequantizeLinear"
        q = self.prod[dq.input[0]]
        assert q.op_type == "QuantizeLinear"
        return q, dq


def fuse(g, block):
    add = next(n for n in g.g.node if n.op_type == "Add" and "/%s/" % block in n.name)
    convs = []
    for t in add.input:
        dq = g.prod[t]
        q = g.prod[dq.input[0]]
        convs.append(g.prod[q.input[0]])
    c3, cd = convs
    assert "conv3" in c3.name and "downsample" in cd.name, (c3.name, cd.name)
    stride = [helper.get_attribute_value(a) for a in cd.attribute if a.name == "strides"][0]
    (w3, b3), (wd, bd) = g.real_weight(c3), g.real_weight(cd)
    qh, dqh = g.qdq_of(c3.input[0])
    qx, dqx = g.qdq_of(cd.input[0])
    sh, sx = float(g.arr(dqh.input[1])), float(g.arr(dqx.input[1]))
    zh, zx = g.arr(dqh.input[2]), g.arr(dqx.input[2])
    assert zh.dtype == zx.dtype and int(zh) == int(zx), "zero points differ"
    sc = max(sh, sx)
    name = "/%s/fused" % block
    g.put(name + "/scale_c", np.asarray(sc, np.float32))
    # h: conv2's output requantized at the common scale (conv3 is its only consumer)
    assert len(g.cons[qh.output[0]]) == 1 and len(g.cons[dqh.output[0]]) == 1
    qh.input[1] = dqh.input[1] = name + "/scale_c"
    # x: its own requantization at the common scale, after its DequantizeLinear
    xin = dqx.output[0]
    nodes = []
    if stride != [1, 1]:
        for nm, v in (("starts", [0, 0]), ("ends", [1 << 30, 1 << 30]), ("axes", [2, 3]), ("steps", stride)):
            g.put(name + "/" + nm, np.asarray(v, np.int64))
        nodes.append(helper.make_node("Slice", [xin, name + "/starts", name + "/ends", name + "/axes", name + "/steps"],
                                      [name + "/xs"], name=name + "/slice"))
        xin = name + "/xs"
    nodes += [helper.make_node("QuantizeLinear", [xin, name + "/scale_c", dqx.input[2]], [name + "/xq"], name=name + "/xQ"),
              helper.make_node("DequantizeLinear", [name + "/xq", name + "/scale_c", dqx.input[2]], [name + "/xdq"], name=name + "/xDQ"),
              helper.make_node("Concat", [c3.input[0], name + "/xdq"], [name + "/cat"], axis=1, name=name + "/concat")]
    # merged weights, requantized per output channel; bias the sum (int32 at scale sc * sw)
    w = np.concatenate([w3, wd], axis=1)
    sw = np.maximum(np.abs(w).reshape(w.shape[0], -1).max(1), 1e-12) / 127
    wq = np.clip(np.rint(w / sw[:, None, None, None]), -127, 127).astype(np.int8)
    bq = np.rint((b3 + bd) / (sc * sw)).astype(np.int32)
    g.put(name + "/w", wq)
    g.put(name + "/w_scale", sw.astype(np.float32))
    g.put(name + "/w_zp", np.zeros(w.shape[0], np.int8))
    g.put(name + "/b", bq)
    g.put(name + "/b_scale", (sc * sw).astype(np.float32))
    g.put(name + "/b_zp", np.zeros(w.shape[0], np.int32))
    nodes += [helper.make_node("DequantizeLinear", [name + "/w", name + "/w_scale", name + "/w_zp"], [name + "/wdq"], axis=0),
              helper.make_node("DequantizeLinear", [name + "/b", name + "/b_scale", name + "/b_zp"], [name + "/bdq"], axis=0),
              helper.make_node("Conv", [name + "/cat", name + "/wdq", name + "/bdq"], [add.output[0]], name=name + "/conv",
                               kernel_shape=[1, 1], pads=[0, 0, 0, 0], strides=[1, 1])]
    at = list(g.g.node).index(add)
    for n in reversed(nodes):
        g.g.node.insert(at, n)
    dead = [add] + [g.prod[t] for t in add.input] + [g.prod[g.prod[t].input[0]] for t in add.input] + [c3, cd]
    for n in dead:
        g.g.node.remove(n)
    g.refresh()
    # drop nodes nothing reads any more (the old weights' DequantizeLinear), then unused initializers
    outs = {o.name for o in g.g.output}
    while True:
        unused = [n for n in g.g.node if all(o not in g.cons and o not in outs for o in n.output)]
        if not unused:
            break
        for n in unused:
            g.g.node.remove(n)
        g.refresh()
    used = {i for n in g.g.node for i in n.input}
    for i in list(g.g.initializer):
        if i.name not in used:
            g.g.initializer.remove(i)
            del g.init[i.name]
    return sh, sx


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("src")
    ap.add_argument("dst")
    ap.add_argument("--blocks", default="layer1.0,layer2.0,layer3.0,layer4.0")
    ap.add_argument("--check", action="store_true", help="compare with the source on onnxruntime (one random input)")
    a = ap.parse_args()
    m = onnx.load(a.src)
    g = Graph(m)
    for b in a.blocks.split(","):
        sh, sx = fuse(g, b)
        print("%s: h scale %.5g, x scale %.5g -> %.5g" % (b, sh, sx, max(sh, sx)))
    del m.graph.value_info[:]
    onnx.checker.check_model(m)
    onnx.save(m, a.dst)
    if a.check:
        import onnxruntime as ort
        r, s = ort.InferenceSession(a.src), ort.InferenceSession(a.dst)
        shape = r.get_inputs()[0].shape
        x = np.random.default_rng(0).standard_normal(shape).astype(np.float32)
        y0 = r.run(None, {r.get_inputs()[0].name: x})[0]
        y1 = s.run(None, {s.get_inputs()[0].name: x})[0]
        print("max diff vs source (ORT): %.3g (logits up to %.3g), top-1 %d %d" % (
            float(np.abs(y0 - y1).max()), float(np.abs(y0).max()), y0.argmax(), y1.argmax()))


if __name__ == "__main__":
    main()
