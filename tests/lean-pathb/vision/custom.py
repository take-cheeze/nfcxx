#!/usr/bin/env python3
"""The operators of the custom domains (scripts/vision_onnx.py --ops), each by its definition in the model, by the fused
standard graph, and, with VISION_OPS=LIBRARY (tools/vision-ops/build.sh), by its kernel alone: a model without the
definitions, which only the kernel can run. All must be equal in every pixel. check.py compares the standard graphs with
ffmpeg and OpenCV themselves.
"""
import os
import sys

import numpy as np
import onnx
import onnxruntime as ort
from onnx import TensorProto, helper, numpy_helper

sys.path.insert(0, os.path.join(os.path.dirname(os.path.abspath(__file__)), "../../../scripts"))
import vision_onnx as v  # noqa: E402

LIBRARY = os.environ.get("VISION_OPS")
CV, FF = v.CV, v.FF
NO_KERNEL = {(FF, "convolution")}
rng = np.random.default_rng(5)
G5 = [a * b for a in (1, 2, 3, 2, 1) for b in (1, 2, 3, 2, 1)]
H, W = 67, 50
count = bad = 0


def expect(name, ok):
    global count, bad
    count += 1
    if not ok:
        bad += 1
        print("FAIL", name)


def refused(name, f):
    try:
        f()
    except ValueError:
        return expect(name, True)
    expect(name + " is not refused", False)


def session(model, kernels=False):
    o = ort.SessionOptions()
    o.log_severity_level = 4
    if kernels:
        o.register_custom_ops_library(LIBRARY)
    return ort.InferenceSession(model.SerializeToString(), o, providers=["CPUExecutionProvider"])


def result(model, x, kernels=False):
    return session(model, kernels).run(None, {"x": x})[0]


def bare(model):
    """Without the definitions."""
    m = onnx.ModelProto()
    m.CopyFrom(model)
    del m.functions[:]
    for n in m.graph.node:
        n.ClearField("overload")
    return m


def model_of(nodes, out="y", elem=TensorProto.UINT8, inits=(), shape=None):
    g = helper.make_graph(nodes, "g", [v.image("x", [H, W])], [helper.make_tensor_value_info(out, elem, shape)], list(inits))
    return helper.make_model(g, opset_imports=[helper.make_opsetid("", 18), helper.make_opsetid(CV, 1), helper.make_opsetid(FF, 1)],
                             ir_version=10)


def cases():
    table = [int(i) for i in rng.integers(0, 256, 256)]
    for d, name in ((CV, "BitwiseNot"), (CV, "Transpose"), (FF, "negate"), (FF, "hflip"), (FF, "vflip"), (FF, "transpose"),
                    (FF, "erosion"), (FF, "dilation")):
        yield d, name, {}
    yield CV, "LUT", dict(table=table)
    yield FF, "lut", dict(table=table)
    for code in (0, 1):
        yield CV, "Flip", dict(flipCode=code)
    for kind in ("binary", "binary_inv", "trunc", "tozero", "tozero_inv"):
        yield CV, "Threshold", dict(thresh=100, maxval=200, type=kind)
    for kind in ("reflect101", "reflect", "replicate", "wrap"):
        yield CV, "CopyMakeBorder", dict(top=3, bottom=5, left=7, right=2, borderType=kind)
    for n in (3, 5):
        yield CV, "GaussianBlur", dict(ksize=n)
    for n in (3, 5, 7):
        for name in ("Blur", "Erode", "Dilate"):
            yield CV, name, dict(ksize=n)
    yield CV, "Filter2D", dict(kernel=[0, -1, 0, -1, 5, -1, 0, -1, 0], divisor=1)
    yield CV, "Filter2D", dict(kernel=[1, 2, 1, 2, 4, 2, 1, 2, 1], divisor=16)
    yield FF, "crop", dict(x=4, y=3, w=20, h=31)
    for border in ("ffmpeg", "reflect101"):
        yield FF, "convolution", dict(matrix=G5, rdiv=float(np.float32(1 / 81)), bias=0.0, border=border)
        yield FF, "convolution", dict(matrix=[1, 0, -1, 2, 0, -2, 1, 0, -1], rdiv=0.25, bias=127.5, border=border)


def main():
    noise = rng.integers(0, 256, (1, 1, H, W), dtype=np.uint8)
    ends = rng.choice(np.array([0, 255], dtype=np.uint8), (1, 1, H, W))
    seen = set()
    for domain, name, attrs in cases():
        seen.add((domain, name))
        what = f"{domain}::{name} {str(attrs)[:60]}"
        m = v.define(model_of([v.custom_node(domain, name, "x", "y", **attrs)]))
        line = v.filter_of(m.graph.node[0])
        again = v.filter_of(v.node_of(line, "x", "y"))
        expect(what + ": line to node and back", v.compile_text([H, W], [line]) == v.compile_text([H, W], [again]))
        for x in (noise, ends):
            want = result(v.build([H, W], [line]), x)
            expect(what + ", the definition", np.array_equal(result(m, x), want))
            expect(what + ", lowered", np.array_equal(result(v.lower(bare(m)), x), want))
            if LIBRARY and (domain, name) not in NO_KERNEL:
                expect(what + ", the kernel", np.array_equal(result(bare(m), x, True), want))
            if LIBRARY:
                expect(what + ", both there", np.array_equal(result(m, x, True), want))
    expect("every operator has a case", seen == set(v.OPS))

    # Filters in a larger model: a value read twice is kept, standard nodes stay, and what is in a row is fused.
    n = helper.make_node
    nodes = [v.custom_node(CV, "BitwiseNot", "x", "a"), v.custom_node(CV, "Flip", "a", "b", flipCode=1),
             v.custom_node(CV, "GaussianBlur", "b", "c", ksize=3), v.custom_node(CV, "BitwiseNot", "b", "d"),
             n("Max", ["c", "d"], ["e"]), v.custom_node(FF, "crop", "e", "f", x=1, y=2, w=32, h=48),
             v.custom_node(FF, "transpose", "f", "g"), n("Cast", ["g"], ["h"], to=TensorProto.FLOAT), n("Mul", ["h", "s"], ["y"])]
    m = model_of(nodes, elem=TensorProto.FLOAT, inits=[numpy_helper.from_array(np.float32(1 / 256), "s")], shape=[1, 1, 32, 48])
    with_defs, flat = v.define(m), v.lower(m)
    a, b = result(with_defs, noise), result(flat, noise)
    neg = 255 - noise[..., ::-1]
    blurred = result(v.build([H, W], ["negate", "hflip", "cv.gaussian 3"]), noise)
    want = np.maximum(blurred, 255 - neg)[..., 2:50, 1:33].swapaxes(2, 3).astype(np.float32) / 256
    expect("a larger model, by definitions", np.array_equal(a, want))
    expect("a larger model, lowered", np.array_equal(b, want))
    expect("lowering leaves standard operators only", all(k.domain == "" for k in flat.graph.node) and not flat.functions)
    expect("lowering what has definitions", np.array_equal(result(v.lower(with_defs), noise), want))
    if LIBRARY:
        expect("a larger model, by kernels", np.array_equal(result(bare(with_defs), noise, True), want))
    twice = model_of([v.custom_node(CV, "BitwiseNot", "x", "a"), v.custom_node(CV, "BitwiseNot", "a", "y")])
    expect("two that cancel are gone", [k.op_type for k in v.lower(twice).graph.node] == ["Identity"])
    small = [v.custom_node(CV, "Blur", "x", "a", ksize=3), v.custom_node(CV, "Blur", "a", "b", ksize=3),
             v.custom_node(FF, "crop", "b", "c", x=0, y=0, w=20, h=20), v.custom_node(CV, "Blur", "c", "y", ksize=3)]
    expect("one definition for each operator and size", len(v.define(model_of(small)).functions) == 3)

    refused("a missing attribute", lambda: v.define(model_of([n("GaussianBlur", ["x"], ["y"], domain=CV)])))
    refused("an unknown operator", lambda: v.define(model_of([n("Canny", ["x"], ["y"], domain=CV)])))
    refused("an even window", lambda: v.define(model_of([v.custom_node(CV, "Blur", "x", "y", ksize=4)])))
    refused("a crop outside", lambda: v.lower(model_of([v.custom_node(FF, "crop", "x", "y", x=40, y=0, w=20, h=20)])))
    refused("a kernel with no exact form", lambda: v.define(model_of(
        [v.custom_node(CV, "Filter2D", "x", "y", kernel=[0, 0, 0, 0, 200, 0, 0, 0, 0], divisor=1)])))
    unknown = model_of([v.custom_node(CV, "BitwiseNot", "x", "y")])
    unknown.graph.input[0].type.tensor_type.shape.dim[2].dim_param = "H"
    refused("a size that is not known", lambda: v.define(unknown))
    print(f"{count - bad} of {count} checks of the custom operators hold ({'with' if LIBRARY else 'without'} the kernels)")
    return bad != 0


if __name__ == "__main__":
    sys.exit(main())
