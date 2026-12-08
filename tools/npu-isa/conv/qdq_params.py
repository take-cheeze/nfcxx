"""Per-conv int8 parameters of a QDQ ONNX model (onnxsim's quantized ResNet50), for the int8 SHAVE conv kernels.

For conv i (graph order) returns: sx, zx (input scale and zero point), wq (int8 weights [cout, cin, k, k]), sw
(per-output-channel weight scales), bias (float32, or float64 when dequantized from the graph's int32 bias), stride, pad, group, k.
Weight zero points must be 0 (symmetric), which onnxsim's quantizer produces.
"""
import numpy as np
import onnx
from onnx import helper, numpy_helper


def _const(init, name):
    return numpy_helper.to_array(init[name])


def conv_params(model):
    g = model.graph
    init = {i.name: i for i in g.initializer}
    prod = {o: n for n in g.node for o in n.output}
    out = []
    for conv in (n for n in g.node if n.op_type == "Conv"):
        a = {t.name: helper.get_attribute_value(t) for t in conv.attribute}
        dx, dw = prod[conv.input[0]], prod[conv.input[1]]
        assert dx.op_type == "DequantizeLinear" and dw.op_type == "DequantizeLinear", conv.name
        sx = float(_const(init, dx.input[1]))
        zx = int(_const(init, dx.input[2])) if len(dx.input) > 2 and dx.input[2] else 0
        wq = _const(init, dw.input[0]).astype(np.int64)
        sw = _const(init, dw.input[1]).astype(np.float32).reshape(-1)
        if len(dw.input) > 2 and dw.input[2]:
            assert not _const(init, dw.input[2]).any(), "asymmetric weights are not supported"
        if sw.size == 1:
            sw = np.full(wq.shape[0], sw[0], np.float32)
        bias = np.zeros(wq.shape[0], np.float32)
        if len(conv.input) > 2 and conv.input[2]:
            bname = conv.input[2]
            if bname in init:
                bias = _const(init, bname).astype(np.float32)
            else:
                db = prod[bname]
                q = _const(init, db.input[0]).astype(np.float64)
                sb = _const(init, db.input[1]).astype(np.float64)
                zb = _const(init, db.input[2]).astype(np.float64) if len(db.input) > 2 and db.input[2] else 0.0
                bias = (q - zb) * sb  # float64, as the reference keeps it
        out.append(dict(sx=sx, zx=zx, wq=wq, sw=sw, bias=bias, stride=int(a.get("strides", [1, 1])[0]),
                        pad=int(a.get("pads", [0, 0, 0, 0])[0]), group=int(a.get("group", 1)), k=int(wq.shape[2])))
    return out


def load(path):
    return conv_params(onnx.load(path))
