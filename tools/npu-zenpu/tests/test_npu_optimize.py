"""The generic path without a device: ov_ir's operators and optimize.py's rewrites, against onnxruntime."""
import os
import sys
import xml.etree.ElementTree as ET

import numpy as np
import pytest
from onnx import TensorProto as T
from onnx import helper as h
from onnx import numpy_helper

HERE = os.path.dirname(os.path.abspath(__file__))
sys.path[:0] = [HERE, os.path.join(HERE, "..")]
import optimize  # noqa: E402
import ov_ir  # noqa: E402

ort = pytest.importorskip("onnxruntime")
RNG = np.random.default_rng(0)


def model(nodes, inits, shape, opset=18, out="y"):
    g = h.make_graph(nodes, "t", [h.make_tensor_value_info("x", T.FLOAT, shape)], [h.make_tensor_value_info(out, T.FLOAT, None)],
                     [numpy_helper.from_array(np.asarray(v), k) for k, v in inits.items()])
    m = h.make_model(g, opset_imports=[h.make_opsetid("", opset)])
    m.ir_version = 9
    return m


def run(m, x):
    return ort.InferenceSession(m.SerializeToString(), providers=["CPUExecutionProvider"]).run(None, {"x": x})[0]


def f32(*shape):
    return RNG.normal(size=shape).astype(np.float32)


def nhwc_block(c=16, size=14, norm=True):
    """A ConvNeXt V2 block as PyTorch exports it."""
    n, w = [], {"dw": f32(c, 1, 7, 7), "k1": f32(c, 4 * c), "b1": f32(4 * c), "k2": f32(4 * c, c), "b2": f32(c), "s": f32(c),
                "b": f32(c), "hw": np.int64([1, 2]), "last": np.int64([-1]), "eps": np.float32(1e-6), "gamma": f32(1, 1, 1, 4 * c)}
    n.append(h.make_node("Conv", ["x", "dw"], ["a"], group=c, pads=[3] * 4))
    n.append(h.make_node("Transpose", ["a"], ["t"], perm=[0, 2, 3, 1]))
    n.append(h.make_node("LayerNormalization", ["t", "s", "b"], ["n"], axis=-1, epsilon=1e-6))
    n.append(h.make_node("MatMul", ["n", "k1"], ["m1"]))
    n.append(h.make_node("Add", ["b1", "m1"], ["l1"]))
    n.append(h.make_node("Relu", ["l1"], ["r"]))
    n.append(h.make_node("ReduceL2", ["r", "hw"], ["g"], keepdims=1))
    n.append(h.make_node("ReduceMean", ["g", "last"], ["gm"], keepdims=1))
    n.append(h.make_node("Add", ["gm", "eps"], ["ge"]))
    n.append(h.make_node("Div", ["g", "ge"], ["nx"]))
    n.append(h.make_node("Mul", ["r", "nx"], ["rn"]))
    n.append(h.make_node("Mul", ["gamma", "rn"], ["rg"]))
    n.append(h.make_node("Add", ["rg", "r"], ["gr"]))
    n.append(h.make_node("MatMul", ["gr", "k2"], ["m2"]))
    n.append(h.make_node("Add", ["m2", "b2"], ["l2"]))
    n.append(h.make_node("Transpose", ["l2"], ["o"], perm=[0, 3, 1, 2]))
    n.append(h.make_node("Add", ["x", "o"], ["y"]))
    return model(n, w, [1, c, size, size])


def kinds(g):
    return [n.op_type for n in g.nodes]


def test_block_rewrites():
    m, x = nhwc_block(), f32(1, 16, 14, 14)
    g = optimize.rewrite(m)
    assert not {"Transpose", "MatMul", "LayerNormalization", "ReduceL2"} & set(kinds(g))
    np.testing.assert_allclose(run(g.model, x), run(m, x), rtol=1e-3, atol=1e-3)


def test_wide_norm_kept():
    g = optimize.rewrite(nhwc_block(c=optimize.NORM_CHANNELS + 8, size=7))
    assert kinds(g).count("LayerNormalization") == 1 and "MatMul" not in kinds(g)


def test_quantized_and_copies_apart():
    """A copy's edits reach its model and not the original's."""
    m, x = nhwc_block(), f32(1, 16, 14, 14)
    g = optimize.rewrite(m)
    before = g.model.SerializeToString()
    keys = sorted(optimize.groups(g), key=str)
    assert {k[0] for k in keys} == {"conv1"}  # the depthwise one reads the graph's input
    tensors = [t for ts in optimize.groups(g).values() for t in ts]
    q = optimize.int8_weights(optimize.uint8_inputs(g.copy(), {t: (-4.0, 4.0) for t in tensors}, keys), smallest=100)
    assert g.model.SerializeToString() == before
    ops = [n.op_type for n in q.model.graph.node]
    assert ops.count("QuantizeLinear") == len(tensors) and ops.count("DequantizeLinear") == len(tensors) + 2
    assert not np.array_equal(run(q.model, x), run(m, x))
    light = optimize.int8_weights(g.copy(), smallest=100)
    y = run(m, x)
    assert np.abs(run(light.model, x) - y).max() < 0.03 * np.abs(y).max()


@pytest.mark.parametrize("axes,keep", [([1, 2], 1), ([1, 2], 0), ([-1], 1), ([3], 0), ([1], 0), ([1, 2, 3], 0)])
def test_layout_reductions(axes, keep):
    n = [h.make_node("Transpose", ["x"], ["t"], perm=[0, 2, 3, 1]), h.make_node("Relu", ["t"], ["r"]),
         h.make_node("ReduceMean", ["r", "ax"], ["y"], keepdims=keep)]
    m, x = model(n, {"ax": np.int64(axes)}, [1, 6, 8, 10]), f32(1, 6, 8, 10)
    g = optimize.rewrite(m)
    np.testing.assert_allclose(run(g.model, x), run(m, x), rtol=1e-5)


def test_layout_boundaries():
    """Something outside of the region reads its middle, and a tensor from outside comes in."""
    n = [h.make_node("Transpose", ["x"], ["t"], perm=[0, 2, 3, 1]), h.make_node("MatMul", ["t", "k"], ["m"]),
         h.make_node("Softmax", ["m"], ["s"], axis=-1), h.make_node("Mul", ["s", "m"], ["p"]),
         h.make_node("Sub", ["p", "c"], ["y"])]
    m, x = model(n, {"k": f32(6, 5), "c": f32(5)}, [1, 6, 8, 10]), f32(1, 6, 8, 10)
    g = optimize.rewrite(m)
    assert "Conv" in kinds(g) and "MatMul" not in kinds(g)
    np.testing.assert_allclose(run(g.model, x), run(m, x), rtol=1e-4, atol=1e-5)


def test_windows():
    for n in range(1, 130):
        w = optimize.windows(n)
        assert w is None or (int(np.prod(w)) == n and max(w, default=1) <= optimize.KERNEL)
    assert optimize.windows(56) == [8, 7] and optimize.windows(13) is None


def test_simplify_dynamic_batch():
    n = [h.make_node("Shape", ["x"], ["s"]), h.make_node("Gather", ["s", "zero"], ["b"], axis=0),
         h.make_node("Unsqueeze", ["b", "zero1"], ["b1"]), h.make_node("Concat", ["b1", "rest"], ["to"], axis=0),
         h.make_node("Reshape", ["x", "to"], ["y"])]
    m = model(n, {"zero": np.int64(0), "zero1": np.int64([0]), "rest": np.int64([-1])}, ["batch", 3, 4])
    s = ov_ir.simplify(m, {"batch": 2})
    assert [k.op_type for k in s.graph.node] == ["Reshape"]
    x = f32(2, 3, 4)
    np.testing.assert_array_equal(run(s, x), run(m, x))
    assert ov_ir.to_ir(ov_ir.simplify(m))[2][1][0][2] == (1, 12)


def layers(m):
    xml, _, io = ov_ir.to_ir(ov_ir.simplify(m))
    return ET.fromstring(xml).find("layers"), io


@pytest.mark.parametrize("node,inits,kind", [
    (("MaxPool", dict(kernel_shape=[3, 3], strides=[2, 2], pads=[1] * 4)), {}, "MaxPool"),
    (("AveragePool", dict(kernel_shape=[2, 2], strides=[2, 2], ceil_mode=1)), {}, "AvgPool"),
    (("GlobalAveragePool", {}), {}, "ReduceMean"), (("Flatten", {}), {}, "Reshape"), (("HardSwish", {}), {}, "HSwish"),
    (("HardSigmoid", {}), {}, "HardSigmoid"), (("LeakyRelu", dict(alpha=0.1)), {}, "PRelu"), (("Elu", {}), {}, "Elu"),
    (("Expand", {}), {"e": np.int64([2, 6, 9, 9])}, "Broadcast"),
    (("ConvTranspose", dict(strides=[2, 2])), {"k": np.zeros((6, 4, 2, 2), np.float32)}, "ConvolutionBackpropData"),
    (("Pad", {}), {"p": np.int64([0, 0, 1, 1, 0, 0, 2, 2])}, "Pad"),
])
def test_operator_shapes(node, inits, kind):
    m = model([h.make_node(node[0], ["x"] + list(inits), ["y"], **node[1])], inits, [1, 6, 9, 9])
    ls, io = layers(m)
    assert kind in [k.get("type") for k in ls]
    assert io[1][0][2] == run(m, f32(1, 6, 9, 9)).shape


def test_unsupported_refused():
    m = model([h.make_node("MaxPool", ["x"], ["y"], kernel_shape=[3, 3], dilations=[2, 2])], {}, [1, 6, 9, 9])
    with pytest.raises(NotImplementedError):
        layers(m)


def test_trim():
    """Conversions stay at the convolution and go at the Sigmoid; its bias becomes float, its weight stays int8."""
    n = [h.make_node("QuantizeLinear", ["x", "s", "z"], ["q"]), h.make_node("DequantizeLinear", ["q", "s", "z"], ["d"]),
         h.make_node("DequantizeLinear", ["w", "ws"], ["wf"]), h.make_node("DequantizeLinear", ["b", "bs"], ["bf"]),
         h.make_node("Conv", ["d", "wf", "bf"], ["c"]), h.make_node("QuantizeLinear", ["c", "s", "z"], ["cq"]),
         h.make_node("DequantizeLinear", ["cq", "s", "z"], ["cd"]), h.make_node("Sigmoid", ["cd"], ["y"])]
    m = model(n, {"s": np.float32(0.05), "z": np.uint8(128), "w": RNG.integers(-127, 128, (4, 3, 1, 1)).astype(np.int8),
                  "ws": np.float32(0.01), "b": np.int32([100, -50, 3, 9]), "bs": np.float32(0.0005)}, [1, 3, 8, 8])
    g, x = optimize.trim(optimize.rewrite(m)), f32(1, 3, 8, 8)
    assert sorted(kinds(g)) == ["Clip", "Conv", "DequantizeLinear", "DequantizeLinear", "QuantizeLinear", "Sigmoid"]
    np.testing.assert_allclose(run(g.model, x), run(m, x), atol=0.25 * 0.05)


@pytest.mark.parametrize("half_last", [True, False])
def test_gelu(half_last):
    c = {"r": np.float32(2 ** 0.5), "one": np.float32(1), "half": np.float32(0.5)}
    n = [h.make_node("Div", ["x", "r"], ["d"]), h.make_node("Erf", ["d"], ["e"]), h.make_node("Add", ["e", "one"], ["a"])]
    n += [h.make_node("Mul", ["x", "a"], ["m"]), h.make_node("Mul", ["m", "half"], ["y"])] if half_last else [
        h.make_node("Mul", ["x", "half"], ["m"]), h.make_node("Mul", ["m", "a"], ["y"])]
    m, x = model(n, c, [2, 50], opset=20), f32(2, 50)
    g = optimize.rewrite(m)
    assert kinds(g) == ["Gelu"]
    np.testing.assert_allclose(run(g.model, x), run(m, x), atol=1e-5)


def test_device_cases_convert():
    """The models of device_ops.py, which runs them on the NPU, get the IR with onnxruntime's shapes."""
    import device_ops
    for name in device_ops.CASES:
        m, x = device_ops.model(name)
        assert layers(m)[1][1][0][2] == run(m, x).shape, name


def test_trim_keeps_the_relu_of_a_range():
    n = [h.make_node("QuantizeLinear", ["x", "s", "z"], ["q"]), h.make_node("DequantizeLinear", ["q", "s", "z"], ["d"]),
         h.make_node("Sigmoid", ["d"], ["y"])]
    m, x = model(n, {"s": np.float32(0.01), "z": np.uint8(0)}, [1, 3, 8, 8]), f32(1, 3, 8, 8)
    g = optimize.trim(optimize.rewrite(m))
    assert "QuantizeLinear" not in kinds(g) and run(g.model, x).min() == 0.5
    np.testing.assert_allclose(run(g.model, x), run(m, x), atol=0.002)


@pytest.mark.parametrize("trans", [0, 1])
def test_rows(trans):
    k = f32(6, 5)
    n = [h.make_node("Reshape", ["x", "to"], ["r"]), h.make_node("Gemm", ["r", "k", "b"], ["y"], transB=trans)]
    m, x = model(n, {"to": np.int64([7, 6]), "k": k.T if trans else k, "b": f32(5)}, [1, 7, 6]), f32(1, 7, 6)
    g = optimize.rewrite(m)
    assert "Gemm" not in kinds(g) and kinds(g).count("Reshape") == 1
    np.testing.assert_allclose(run(g.model, x), run(m, x), rtol=1e-5, atol=1e-5)


@pytest.mark.parametrize("opset", [18, 20])
def test_gelu_behind_conversions(opset):
    n, last = [], ["x", 0]

    def step(kind, *others):
        out = "t%d" % last[1]
        n.append(h.make_node(kind, [last[0]] + list(others), [out]))
        n.append(h.make_node("QuantizeLinear", [out, "s", "z"], [out + "q"]))
        n.append(h.make_node("DequantizeLinear", [out + "q", "s", "z"], [out + "d"]))
        last[:] = [out + "d", last[1] + 1]

    step("Div", "r")
    step("Erf")
    step("Add", "one")
    step("Mul", "x")
    n.append(h.make_node("Mul", [last[0], "half"], ["y"]))
    c = {"r": np.float32(2 ** 0.5), "one": np.float32(1), "half": np.float32(0.5), "s": np.float32(0.04), "z": np.uint8(100)}
    m, x = model(n, c, [2, 50], opset=opset), f32(2, 50)
    g = optimize.rewrite(m)
    assert kinds(g) == (["Gelu"] if opset == 20 else ["Div", "Erf", "Add", "Mul", "Mul"])
    np.testing.assert_allclose(run(g.model, x), run(m, x), atol=0.1)


def test_linear_inputs():
    n = [h.make_node("Relu", ["x"], ["r"]), h.make_node("MatMul", ["r", "k"], ["y"])]
    m, x = model(n, {"k": f32(6, 5)}, [1, 7, 6]), f32(1, 7, 6)
    g = optimize.rewrite(m)
    assert optimize.groups(g) == {("linear", "Relu", "7x6"): ["r"]}
    q = optimize.int8_weights(optimize.uint8_inputs(g.copy(), {"r": (0.0, 3.5)}, list(optimize.groups(g))), smallest=1)
    assert kinds(q).count("QuantizeLinear") == 1
    np.testing.assert_allclose(run(q.model, x), run(m, x), atol=0.15)


@pytest.mark.parametrize("opset", [13, 18])
@pytest.mark.parametrize("kind", ["conv", "conv_no_bias", "gemm", "matmul"])
def test_rebias(kind, opset):
    """The mean of each channel comes back after quantizing, with no operator added."""
    shape = [2, 6] if kind == "gemm" else [1, 7, 6] if kind == "matmul" else [1, 6, 9, 9]
    c = {"k": f32(5, 6, 3, 3) if "conv" in kind else f32(6, 5), "b": f32(5)}
    n = [h.make_node("Relu", ["x"], ["r"])]
    if kind == "matmul":
        n += [h.make_node("MatMul", ["r", "k"], ["m"]), h.make_node("Add", ["b", "m"], ["y"])]
    else:
        n += [h.make_node("Gemm" if kind == "gemm" else "Conv", ["r", "k"] + ["b"] * (kind != "conv_no_bias"), ["y"])]
    m = model(n, c, shape, opset)
    g = optimize.Graph(m)
    q = optimize.uint8_inputs(g.copy(), {"r": (0.0, 1.0)}, list(optimize.groups(g)))  # too narrow, so it drifts
    q = optimize.int8_weights(q, smallest=1)
    data = [{"x": f32(*shape)} for _ in range(4)]
    d, found = optimize.drift(g, q)
    sess = ort.InferenceSession(d.SerializeToString(), providers=["CPUExecutionProvider"])
    runs = [sess.run(list(found.values()), x) for x in data]
    fixed = optimize.rebias(q.copy(), {k: np.mean(v, 0) for k, v in zip(found, zip(*runs))})
    assert kinds(fixed) == kinds(q)

    def mean(v):
        y = np.mean([run(v, x["x"]) for x in data], 0)
        return y.mean((0, 2, 3)) if "conv" in kind else y.reshape(-1, 5).mean(0)

    assert np.abs(mean(q.model) - mean(m)).max() > 0.05
    np.testing.assert_allclose(mean(fixed.model), mean(m), atol=1e-4)


def test_rebias_leaves_a_lone_matmul():
    m = model([h.make_node("MatMul", ["x", "k"], ["y"])], {"k": f32(6, 5)}, [1, 7, 6])
    g = optimize.Graph(m)
    assert kinds(optimize.rebias(g.copy(), {"y": np.ones(5)})) == ["MatMul"]


def test_a_dying_compiler_costs_one_form(monkeypatch, tmp_path):
    """An abort of the driver's compiler is an error of that form, not of the tool."""
    import onnx_npu
    fake = tmp_path / "python"
    fake.write_text("#!/bin/sh\nkill -ABRT $$\n")
    fake.chmod(0o755)
    monkeypatch.setattr(sys, "executable", str(fake))
    g = optimize.Graph(model([h.make_node("Relu", ["x"], ["y"])], {}, [1, 4]))
    with pytest.raises(onnx_npu.CompileError, match="signal 6"):
        onnx_npu.blob_of(g)
    with pytest.raises(SystemExit, match="no form compiles"):
        onnx_npu.fastest({"a": g}, log=lambda s: None)
