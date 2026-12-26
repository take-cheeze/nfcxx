#!/usr/bin/env python3
"""Tests for scripts/onnx_legalize.py and onnxsim.simplify(..., custom_rewriter=...) integration."""
import json
import os
import sys

import onnx
from onnx import TensorProto, helper
import onnxsim

sys.path.insert(0, os.path.join(os.path.dirname(__file__), "..", "..", "..", "scripts"))
import onnx_legalize  # noqa: E402


def build_model():
    x = helper.make_tensor_value_info("x", TensorProto.FLOAT, [1, 1, 5, 4])
    w = helper.make_tensor("w", TensorProto.FLOAT, [1, 1, 3, 3], [1.0] * 9)
    a = helper.make_tensor_value_info("a", TensorProto.FLOAT, [3, 2])
    b = helper.make_tensor("b", TensorProto.FLOAT, [3, 4], [1.0] * 12)
    y_mp = helper.make_tensor_value_info("y_mp", TensorProto.FLOAT, [1, 1, 2, 1])
    y_gemm = helper.make_tensor_value_info("y_gemm", TensorProto.FLOAT, [2, 4])

    conv = helper.make_node("Conv", ["x", "w"], ["c"], auto_pad="SAME_UPPER", strides=[2, 2])
    mp = helper.make_node("MaxPool", ["c"], ["y_mp"], kernel_shape=[2, 2], storage_order=1)
    gemm = helper.make_node("Gemm", ["a", "b"], ["y_gemm"], transA=1)
    graph = helper.make_graph([conv, mp, gemm], "legalize_test", [x, a], [y_mp, y_gemm], [w, b])
    return helper.make_model(graph, opset_imports=[helper.make_opsetid("", 17)])


def check_same_pads():   # the cases of scripts/uopgen/targets/onnx_graph.rb
    with open(os.path.join(os.path.dirname(__file__), "..", "onnx_graph", "same_pads.json")) as f:
        for c in json.load(f):
            got = onnx_legalize._same_pads(c["auto_pad"], c["spatial"], c["kernel"], c["strides"], c["dilations"])
            assert got == (c["begin"], c["end"]), f"{c}: {got}"


def main():
    check_same_pads()
    m = build_model()
    simplified, ok = onnxsim.simplify(m, custom_rewriter=onnx_legalize.as_custom_rewriter())
    assert ok, "onnxsim.simplify failed"
    ops = [n.op_type for n in simplified.graph.node]
    assert "Transpose" in ops, f"expected Transpose from Gemm transA=1, got {ops}"
    for n in simplified.graph.node:
        if n.op_type == "Conv":
            assert onnx_legalize._attr_str(n, "auto_pad", "") == "NOTSET"
            assert onnx_legalize._attr_ints(n, "pads") == [1, 0, 1, 1]
        elif n.op_type == "MaxPool":
            assert onnx_legalize._attr_int(n, "storage_order", -1) == 0
        elif n.op_type == "Gemm":
            assert onnx_legalize._attr_int(n, "transA", -1) == 0
    print("tests/uop/metis/test_onnx_legalize.py: passed (onnxsim %s)" % onnxsim.__version__)


if __name__ == "__main__":
    main()
