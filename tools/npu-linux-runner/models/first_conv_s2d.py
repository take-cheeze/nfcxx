"""Rewrite the first convolution of a ResNet-style model (KxK, stride 2, on C channels) to take a space-to-depth input.

A 3-channel input fills the NPU's DPU poorly. The rewritten model takes [N, 4C, H/2, W/2], where channel
(r*2+s)*C + c holds x[c, 2p+r, 2q+s] (the layout of ONNX SpaceToDepth, block 2; s2d_input below makes it on the
host), and the first conv becomes a ceil((K+1)/2)-square stride-1 conv with asymmetric pads. The result is exactly
the original model's: the weights are only rearranged (zero-padded by one row and column when the pad is odd).
Float and QDQ models alike: a per-tensor QuantizeLinear/DequantizeLinear on the input stays, on the new input.

Usage:
  python first_conv_s2d.py MODEL.onnx OUT.onnx [--check]    # --check: compare both on onnxruntime
"""
import sys, numpy as np, onnx
from onnx import helper, numpy_helper

def s2d_input(x):
    n, c, h, w = x.shape
    return x.reshape(n, c, h // 2, 2, w // 2, 2).transpose(0, 3, 5, 1, 2, 4).reshape(n, 4 * c, h // 2, w // 2)


def rewrite(src, dst):
    m = onnx.load(src)
    g = m.graph
    inp = g.input[0]
    init = {i.name: i for i in g.initializer}
    prod = {o: n for n in g.node for o in n.output}
    # the first Conv in node order: the stem
    conv = next(n for n in g.node if n.op_type == "Conv")
    src_name, hops = conv.input[0], 0
    while src_name != inp.name and src_name in prod and prod[src_name].op_type in ("QuantizeLinear", "DequantizeLinear"):
        src_name, hops = prod[src_name].input[0], hops + 1
    assert src_name == inp.name, "the first Conv does not read the graph input (through Q/DQ only)"
    attrs = {a.name: helper.get_attribute_value(a) for a in conv.attribute}
    k = attrs["kernel_shape"][0]; p = attrs["pads"][0]
    assert attrs["strides"] == [2, 2] and attrs.get("group", 1) == 1 and attrs["kernel_shape"] == [k, k]
    wname = conv.input[1]
    wdq = prod.get(wname)
    wkey = wdq.input[0] if wdq is not None and wdq.op_type == "DequantizeLinear" else wname
    w = numpy_helper.to_array(init[wkey])
    O, C = w.shape[:2]
    # pad the kernel by one leading row and column when p is odd, so that p + off is even
    off = p % 2
    K2 = (k + off + 1) // 2
    wp = np.zeros((O, C, 2 * K2, 2 * K2), w.dtype)
    if wdq is not None and wdq.op_type == "DequantizeLinear" and len(wdq.input) > 2:
        zp = numpy_helper.to_array(init[wdq.input[2]]).reshape(-1, 1, 1, 1) if wdq.input[2] in init else 0
        wp += np.asarray(zp, w.dtype)
    wp[:, :, off:off + k, off:off + k] = w
    # W2[o, (r*2+s)*C + c, a, b] = wp[o, c, 2a+r, 2b+s]
    w2 = wp.reshape(O, C, K2, 2, K2, 2).transpose(0, 3, 5, 1, 2, 4).reshape(O, 4 * C, K2, K2)
    init[wkey].CopyFrom(numpy_helper.from_array(np.ascontiguousarray(w2), wkey))
    lo = (p + off) // 2
    hi = K2 - 1 - lo
    for a in conv.attribute:
        if a.name == "kernel_shape": a.ints[:] = [K2, K2]
        if a.name == "strides": a.ints[:] = [1, 1]
        if a.name == "pads": a.ints[:] = [lo, lo, hi, hi]
    dims = inp.type.tensor_type.shape.dim
    dims[1].dim_value *= 4; dims[2].dim_value //= 2; dims[3].dim_value //= 2
    del g.value_info[:]
    onnx.checker.check_model(m)
    onnx.save(m, dst)
    return k, K2, (lo, hi)


if __name__ == "__main__":
    print(rewrite(sys.argv[1], sys.argv[2]))
    if "--check" in sys.argv[3:]:
        import onnxruntime as ort
        x = np.random.default_rng(0).standard_normal((1, 3, 224, 224)).astype(np.float32)
        r = ort.InferenceSession(sys.argv[1])
        a = r.run(None, {r.get_inputs()[0].name: x})[0]
        s = ort.InferenceSession(sys.argv[2])
        b = s.run(None, {s.get_inputs()[0].name: s2d_input(x)})[0]
        print("max diff vs original (ORT):", float(np.abs(a - b).max()), "top1", a.argmax(), b.argmax())
