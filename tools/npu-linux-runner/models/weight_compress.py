"""Weight-only compression: requantize a model's Conv and MatMul weights to int8 or int4, as an OpenVINO IR.

Every Convolution or MatMul whose weight is constant (a float Constant, or a dequantized one such as a QDQ model's
int8 weight) gets symmetric per-output-channel weights of --bits bits, as Constant(i8 or i4) -> Convert -> Multiply
by the scale. The activations are left alone: a float model stays float (computed in FP16 on the NPU), and a QDQ
model keeps its activation quantization.

  --form f16   Convert to f16 and Multiply by an f16 scale: the form OpenVINO's weight compression gives a float model.
  --form dq    Convert to f32, Subtract a zero point of 0, Multiply: the form the ONNX frontend gives DequantizeLinear.
               On a QDQ model this keeps the NPU's int8 convolutions at --bits 8; at --bits 4 they fall back to FP16.

Usage:
  python weight_compress.py MODEL.onnx OUT.xml --bits 4 [--form f16|dq]
  python compile_knobs.py OUT.xml default        # time it
"""
import argparse
import sys

import numpy as np


def constant_value(node):
    """The float value of a constant subgraph (Constant, Convert, Reshape, Subtract, Multiply), such as a
    dequantized int8 weight; None if the node is not constant."""
    t = node.get_type_name()
    if t == "Constant":
        return node.get_data().astype(np.float32)
    args = [constant_value(node.input_value(i).get_node()) for i in range(node.get_input_size())]
    if any(a is None for a in args):
        return None
    if t == "Convert":
        return args[0]
    if t == "Reshape":
        return args[0].reshape(node.get_output_partial_shape(0).to_shape())
    if t == "Subtract":
        return args[0] - args[1]
    if t == "Multiply":
        return args[0] * args[1]
    return None


def compress(src, dst, bits, form="f16"):
    import openvino as ov
    import openvino.opset13 as ops
    m = ov.Core().read_model(src)
    qmax = 2 ** (bits - 1) - 1
    etype = ov.Type.i4 if bits == 4 else ov.Type.i8
    n = 0
    for op in m.get_ordered_ops():
        t = op.get_type_name()
        if t not in ("Convolution", "MatMul"):
            continue
        wsrc = op.input_value(1)
        w = constant_value(wsrc.get_node())
        if w is None:
            continue
        transpose = t == "MatMul" and not op.get_attributes().get("transpose_b", False)
        wo = w.T if transpose else w  # output channels first
        shape = (wo.shape[0],) + (1,) * (wo.ndim - 1)
        s = np.abs(wo.reshape(wo.shape[0], -1)).max(axis=1).reshape(shape) / qmax
        s[s == 0] = 1
        q = np.clip(np.round(wo / s), -qmax - 1, qmax).astype(np.int8)
        if form == "dq":
            deq = ops.subtract(ops.convert(ops.constant(q, dtype=etype), ov.Type.f32),
                               ops.constant(np.zeros(shape, np.float32)))
            deq = ops.multiply(deq, ops.constant(s.astype(np.float32)))
        else:
            deq = ops.multiply(ops.convert(ops.constant(q, dtype=etype), ov.Type.f16),
                               ops.constant(s.astype(np.float16)))
        if deq.get_output_element_type(0) != wsrc.get_element_type():
            deq = ops.convert(deq, wsrc.get_element_type())
        if transpose:
            deq = ops.transpose(deq, ops.constant(np.array([1, 0], np.int64)))
        op.input(1).replace_source_output(deq.output(0))
        n += 1
    m.validate_nodes_and_infer_types()
    ov.save_model(m, dst, compress_to_fp16=False)
    return n


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("model")
    ap.add_argument("out", help="OpenVINO IR (.xml; the .bin goes next to it)")
    ap.add_argument("--bits", type=int, choices=(4, 8), required=True)
    ap.add_argument("--form", choices=("f16", "dq"), default="f16")
    args = ap.parse_args()
    print("%s: %d weights compressed to int%d" % (args.out, compress(args.model, args.out, args.bits, args.form),
                                                   args.bits))
    return 0


if __name__ == "__main__":
    sys.exit(main())
