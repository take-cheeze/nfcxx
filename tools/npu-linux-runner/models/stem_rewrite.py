"""Rewrite the input side of a space-to-depth model (first_conv_s2d.py) so that the NPU starts the stem conv sooner.

--u8      The graph input becomes the quantized image (uint8, the input QuantizeLinear's scale and zero point): the
          QuantizeLinear goes to the host, and the NPU skips the PermuteQuantize of the input (QDQ models only).
--nhwc    The host hands the input over as NHWC (compile with `compile_tool -il NHWC -iml NCHW`; the model itself is
          unchanged): the compiler fuses the input's transpose into its quantization on the DPU. Not with --u8: the
          compiler then converts the uint8 input to fp16 on SHAVE and loses the int8 stem (so does a Transpose in the
          graph, before or after the input's DequantizeLinear).
--unfold  The stem conv's kernel columns go into the channels: input [N, KW*C, H, W] with channel kx*C + c holding
          the s2d input's channel c at column x + kx (padded on the host), and the KHxKW conv becomes a KHx1 conv. The
          DPU sees KW*C = 48 input channels instead of 12 (expanded to 16 by the compiler). The weights are only
          rearranged, so the result is exact.

The model records what the host must do in its metadata ("stem_input": "s2d[,unfold:PL:PR:KW][,u8:SCALE:ZP][,nhwc]");
prepare(model, x) turns a [N, 3, H, W] float image into the model's input.

Usage:
  python stem_rewrite.py S2D_MODEL.onnx OUT.onnx [--u8] [--unfold] [--nhwc] [--check ORIGINAL.onnx]
"""
import argparse

import numpy as np
import onnx
from first_conv_s2d import s2d_input
from onnx import helper, numpy_helper


def rewrite(src, dst, u8=False, unfold=False, nhwc=False):
    m = onnx.load(src)
    g = m.graph
    inp = g.input[0]
    init = {i.name: i for i in g.initializer}
    prod = {o: n for n in g.node for o in n.output}
    tags = ["s2d"]
    conv = next(n for n in g.node if n.op_type == "Conv")
    if unfold:
        attrs = {a.name: helper.get_attribute_value(a) for a in conv.attribute}
        kh, kw = attrs["kernel_shape"]
        t, l, b, r = attrs["pads"]
        wdq = prod[conv.input[1]]
        wkey = wdq.input[0] if wdq.op_type == "DequantizeLinear" else conv.input[1]
        w = numpy_helper.to_array(init[wkey])
        O, C = w.shape[:2]
        # W'[o, kx*C + c, ky, 0] = W[o, c, ky, kx]
        w2 = w.transpose(0, 3, 1, 2).reshape(O, kw * C, kh, 1)
        init[wkey].CopyFrom(numpy_helper.from_array(np.ascontiguousarray(w2), wkey))
        for a in conv.attribute:
            if a.name == "kernel_shape":
                a.ints[:] = [kh, 1]
            if a.name == "pads":
                a.ints[:] = [t, 0, b, 0]
        inp.type.tensor_type.shape.dim[1].dim_value = kw * C
        tags.append("unfold:%d:%d:%d" % (l, r, kw))
    if u8:
        q = next(n for n in g.node if n.op_type == "QuantizeLinear" and n.input[0] == inp.name)
        scale = float(numpy_helper.to_array(init[q.input[1]]))
        zp = int(numpy_helper.to_array(init[q.input[2]]))
        if numpy_helper.to_array(init[q.input[2]]).dtype != np.uint8:
            raise ValueError("the input's zero point is not uint8")
        for n in g.node:
            for k, x in enumerate(n.input):
                if x == q.output[0]:
                    n.input[k] = inp.name
        g.node.remove(q)
        inp.type.tensor_type.elem_type = onnx.TensorProto.UINT8
        tags.append("u8:%r:%d" % (scale, zp))
    if nhwc:
        if u8:
            raise ValueError("--nhwc with --u8: the compiler then converts the uint8 input to fp16 on SHAVE (no int8 stem)")
        tags.append("nhwc")
    del g.value_info[:]
    m.metadata_props.add(key="stem_input", value=",".join(tags))
    onnx.checker.check_model(m)
    onnx.save(m, dst)
    return tags


def stem_input(model):
    """The model's "stem_input" tags (a loaded ModelProto or a path); [] for an unmodified model."""
    if isinstance(model, str):
        model = onnx.load(model, load_external_data=False)
    tags = {p.key: p.value for p in model.metadata_props}.get("stem_input")
    if tags:
        return tags.split(",")
    return ["s2d"] if model.graph.input[0].type.tensor_type.shape.dim[1].dim_value == 12 else []


def prepare(tags, x):
    """The model's input for float images x [N, 3, H, W], given its stem_input() tags. With both unfold and u8 the
    image is quantized first and unfolded in uint8, padded with the zero point (the quantized 0): the same bytes, at a
    quarter of the work."""
    opts = {t.split(":")[0]: t.split(":")[1:] for t in tags}
    pad = 0
    if "s2d" in opts:
        x = s2d_input(x)
    if "u8" in opts:
        scale, zp = float(opts["u8"][0]), int(opts["u8"][1])
        x = np.clip(np.rint(x / scale) + zp, 0, 255).astype(np.uint8)
        pad = zp
    if "unfold" in opts:
        pl, pr, kw = map(int, opts["unfold"])
        n, c, h, w = x.shape
        xp = np.pad(x, ((0, 0), (0, 0), (0, 0), (pl, pr)), constant_values=pad)  # zero in the real domain
        x = np.concatenate([xp[:, :, :, kx:kx + w] for kx in range(kw)], axis=1)
    if "nhwc" in opts:
        x = np.ascontiguousarray(x.transpose(0, 2, 3, 1))
    return x


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("src")
    ap.add_argument("dst")
    ap.add_argument("--u8", action="store_true")
    ap.add_argument("--unfold", action="store_true")
    ap.add_argument("--nhwc", action="store_true")
    ap.add_argument("--check", help="the original (3-channel) model: compare on onnxruntime")
    a = ap.parse_args()
    tags = rewrite(a.src, a.dst, a.u8, a.unfold, a.nhwc)
    print(",".join(tags))
    if a.check:
        import onnxruntime as ort
        x = np.random.default_rng(0).standard_normal((1, 3, 224, 224)).astype(np.float32)
        r = ort.InferenceSession(a.check)
        ref = r.run(None, {r.get_inputs()[0].name: x})[0]
        s = ort.InferenceSession(a.dst)
        y = s.run(None, {s.get_inputs()[0].name: prepare([t for t in tags if t != "nhwc"], x)})[0]  # the model is NCHW
        print("max diff vs original (ORT): %g, top-1 %d %d" % (float(np.abs(ref - y).max()), ref.argmax(), y.argmax()))


if __name__ == "__main__":
    main()
