#!/usr/bin/env python3
"""ffmpeg and OpenCV filters as an ONNX model, by the proved compiler in lean/Vision.

    scripts/vision_onnx.py -o OUT.onnx "1080 1920" hflip "cv.gaussian 5" negate

The filters are listed in lean/Vision/Text.lean. This file only puts the lines that vision_onnx answers into a protobuf.
The model takes and gives one plane of 8-bit pixels, [1, 1, H, W]. VISION_ONNX=PATH names the compiler (default: the lake
build, `cd lean && lake build vision_onnx`).
"""
import argparse
import os
import subprocess
import sys

import numpy as np
from onnx import TensorProto, checker, helper, numpy_helper

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
TYPES = {"u8": np.uint8, "i8": np.int8, "i32": np.int32, "i64": np.int64}


def compile_text(size, filters):
    """The answer of the compiler, or ValueError with its reason."""
    exe = os.environ.get("VISION_ONNX") or os.path.join(ROOT, "lean/.lake/build/bin/vision_onnx")
    got = subprocess.run([exe, "%d %d" % size, *filters], capture_output=True, text=True)
    if not got.stdout.startswith("ok"):
        raise ValueError((got.stdout or got.stderr).strip())
    return got.stdout


def model_of(size, text):
    lines = text.splitlines()
    out_size = [int(v) for v in lines[0].split()[1:]]
    nodes, inits, last = [], [], "v0"
    for line in lines[1:]:
        kind, rest = line.split(" ", 1)
        if kind == "i":
            name, dtype, dims, *vals = rest.split()
            shape = [] if dims == "-" else [int(d) for d in dims.split(",")]
            if dtype == "f32":
                value = np.float32(np.ldexp(float(vals[0]), -int(vals[1])))
            else:
                value = np.array([int(v) for v in vals], dtype=TYPES[dtype]).reshape(shape)
            inits.append(numpy_helper.from_array(np.asarray(value), name))
        else:
            left, right = rest.split(";")
            op, last, *ins = left.split()
            attrs = {}
            for a in right.split():
                key, vals = a.split("=")
                vals = [int(v) for v in vals.split(",")]
                attrs[key] = vals if len(vals) > 1 else vals[0]
            nodes.append(helper.make_node(op, ins, [last], **attrs))
    if not nodes:
        nodes, last = [helper.make_node("Identity", ["v0"], ["v1"])], "v1"
    graph = helper.make_graph(
        nodes, "vision",
        [helper.make_tensor_value_info("v0", TensorProto.UINT8, [1, 1, *size])],
        [helper.make_tensor_value_info(last, TensorProto.UINT8, [1, 1, *out_size])], inits)
    model = helper.make_model(graph, opset_imports=[helper.make_opsetid("", 18)], ir_version=8)
    checker.check_model(model, full_check=True)
    return model


def build(size, filters):
    return model_of(size, compile_text(size, filters))


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("-o", required=True, metavar="OUT.onnx")
    ap.add_argument("size", help='"H W"')
    ap.add_argument("filter", nargs="*")
    a = ap.parse_args()
    try:
        model = build(tuple(int(v) for v in a.size.split()), a.filter)
    except ValueError as e:
        sys.exit("vision_onnx: %s" % e)
    with open(a.o, "wb") as f:
        f.write(model.SerializeToString())


if __name__ == "__main__":
    main()
