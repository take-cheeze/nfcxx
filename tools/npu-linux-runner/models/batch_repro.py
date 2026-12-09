"""Minimal reproducer: OpenVINO's NPU compiler gives wrong results for images 1..N-1 of a batch.

Builds chains of `depth` (Conv 1x1 + Relu) pairs with random weights, input N x C x H x W, compiles each for the NPU with
compile_tool (ovnpu.compile_blob), and compares every image of the batch with onnxruntime. Prints one line per
configuration with the relative error of each image; FAIL when any image is off by more than 1e-2.

Usage:
  python batch_repro.py [--batch 1,2,4] [--depth 1,2,3,4] [--hw 56] [--ch 64] [--precision FP32]
Needs OPENVINO_COMPILE_TOOL and the level-zero loader on LD_LIBRARY_PATH (see README.md).
"""
import argparse
import os
import sys

import numpy as np


def chain_model(batch, ch, hw, depth, seed=0):
    import onnx
    from onnx import TensorProto, helper, numpy_helper
    rng = np.random.default_rng(seed)
    nodes, inits = [], []
    x = "input"
    for k in range(depth):
        w = (rng.standard_normal((ch, ch, 1, 1)) / np.sqrt(ch)).astype(np.float32)
        b = (0.1 * rng.standard_normal(ch)).astype(np.float32)
        inits += [numpy_helper.from_array(w, "w%d" % k), numpy_helper.from_array(b, "b%d" % k)]
        nodes.append(helper.make_node("Conv", [x, "w%d" % k, "b%d" % k], ["c%d" % k], kernel_shape=[1, 1]))
        nodes.append(helper.make_node("Relu", ["c%d" % k], ["r%d" % k]))
        x = "r%d" % k
    g = helper.make_graph(nodes, "chain", [helper.make_tensor_value_info("input", TensorProto.FLOAT, [batch, ch, hw, hw])],
                          [helper.make_tensor_value_info(x, TensorProto.FLOAT, [batch, ch, hw, hw])], inits)
    m = helper.make_model(g, opset_imports=[helper.make_opsetid("", 17)])
    m.ir_version = 8
    onnx.checker.check_model(m)
    return m


def check(batch, ch, hw, depth, precision):
    """Per-image relative error of the NPU against onnxruntime."""
    import onnxruntime as ort
    sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
    import ovnpu
    m = chain_model(batch, ch, hw, depth)
    x = np.random.default_rng(1).standard_normal((batch, ch, hw, hw), dtype=np.float32)
    ref = ort.InferenceSession(m.SerializeToString(), providers=["CPUExecutionProvider"]).run(None, {"input": x})[0]
    cm = ovnpu.load(ovnpu.compile_blob(m, precision, tag="batchrepro_b%d_c%d_hw%d_d%d" % (batch, ch, hw, depth)))
    xx = x.astype(np.float16 if precision == "FP16" else np.float32)
    got = np.asarray(cm({0: xx})[0]).astype(np.float32).reshape(ref.shape)
    err = np.abs(got - ref).reshape(batch, -1).max(1)
    return err / (np.abs(ref).reshape(batch, -1).max(1) + 1e-9)


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ints = lambda s: [int(v) for v in s.split(",")]  # noqa: E731
    ap.add_argument("--batch", type=ints, default=[1, 2, 4])
    ap.add_argument("--depth", type=ints, default=[1, 2, 3, 4])
    ap.add_argument("--hw", type=ints, default=[56])
    ap.add_argument("--ch", type=ints, default=[64])
    ap.add_argument("--precision", choices=("FP16", "FP32"), default="FP32")
    args = ap.parse_args()
    fails = 0
    for ch in args.ch:
        for hw in args.hw:
            for depth in args.depth:
                for b in args.batch:
                    rel = check(b, ch, hw, depth, args.precision)
                    bad = rel.max() > 1e-2
                    fails += bad
                    print("batch %2d  ch %4d  hw %3d  depth %d (%d ops)  %s  per-image rel err: %s" % (
                        b, ch, hw, depth, 2 * depth, "FAIL" if bad else "ok  ", " ".join("%.1e" % r for r in rel)), flush=True)
    return 1 if fails else 0


if __name__ == "__main__":
    sys.exit(main())
