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
    m = model([h.make_node("MaxPool", ["x"], ["y", "i"], kernel_shape=[3, 3])], {}, [1, 6, 9, 9])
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


def test_generated_operators_agree():
    """Every operator of device_ops.py after `simplify`, where what the IR lacks is written as others, in onnxruntime."""
    import device_ops
    for name in device_ops.CASES:
        m, x = device_ops.model(name)
        s = ov_ir.simplify(m)
        np.testing.assert_allclose(run(s, x), run(m, x), atol=1e-4, err_msg=name)


def simplified(text, x, left=()):
    """onnxruntime's results before and after `simplify`; `left`: what must be gone."""
    import onnx.parser
    m = onnx.parser.parse_model(text)
    s = ov_ir.simplify(m)
    assert not {n.op_type for n in s.graph.node} & set(left)
    ov_ir.to_ir(s)
    a, b = (ort.InferenceSession(k.SerializeToString(), providers=["CPUExecutionProvider"]).run(None, {"x": x}) for k in (m, s))
    for u, v in zip(a, b):
        np.testing.assert_allclose(v, u, atol=1e-5)


HEAD = '<ir_version: 9, opset_import: ["" : %d]> '


def test_if():
    simplified(HEAD % 18 + """g (float[n, 4] x) => (float[n, 4] y) {
        s = Shape(x)  one = Constant<value_ints = [1]>()  d = Gather(s, one)  four = Constant<value_ints = [4]>()
        c = Equal(d, four)
        z = If(c)<then_branch = t () => (float[n, 4] a) { a = Mul(x, x) }, else_branch = e () => (float[n, 4] b) { b = Neg(x) }>
        y = Add(z, x)
    }""", f32(1, 4), ["If"])


@pytest.mark.parametrize("opset", [11, 18])
def test_loop(opset):
    """Two states, one value a turn, and a nested If that reads a tensor of the outer graph."""
    simplified(HEAD % opset + """g (float[2, 4] x) => (float[2, 4] y, float[k, 2, 4] all) <int64 n = {3}, bool t = {1}> {
        y, all = Loop(n, t, x)<body = b (int64 i, bool c, float[2, 4] v) => (bool o, float[2, 4] w, float[2, 4] u)
          <int64 one = {1}> {
            o = Identity(c)  first = Less(i, one)
            w = If(first)<then_branch = p () => (float[2, 4] q) { q = Mul(v, x) },
                          else_branch = r () => (float[2, 4] s) { s = Add(v, x) }>
            f = Cast<to = 1>(i)  u = Mul(w, f)
        }>
    }""", f32(2, 4), ["Loop", "If"])


def test_loop_that_the_data_ends():
    with pytest.raises(NotImplementedError, match="the data decides"):
        simplified(HEAD % 18 + """g (float[2] x) => (float[2] y) <int64 n = {3}, bool t = {1}> {
            y = Loop(n, t, x)<body = b (int64 i, bool c, float[2] v) => (bool o, float[2] w) {
                w = Add(v, x)  m = ReduceSum<keepdims = 0>(w)  z = Constant<value_float = 0.0>()  o = Less(z, m)
            }>
        }""", f32(2))


def test_scan():
    simplified(HEAD % 18 + """g (float[5, 3] x) => (float[3] y, float[5, 3] z) <float[3] s = {0, 0, 0}> {
        y, z = Scan(s, x)<num_scan_inputs = 1, scan_input_directions = [1], body = b (float[3] a, float[3] v)
          => (float[3] c, float[3] d) { c = Add(a, v)  d = Mul(c, c) }>
    }""", f32(5, 3), ["Scan"])


def test_integer_operators():
    """QLinearConv, QLinearMatMul and the dynamic kind as conversions around the float operators."""
    k = RNG.integers(-100, 100, (5, 6, 3, 3)).astype(np.int8)
    c = {"k": k, "xs": np.float32(0.03), "xz": np.uint8(120), "ks": np.abs(f32(5)) / 100 + 0.001, "kz": np.zeros(5, np.int8),
         "b": RNG.integers(-500, 500, 5).astype(np.int32), "ys": np.float32(0.1), "yz": np.uint8(110),
         "m": RNG.integers(-100, 100, (7, 4)).astype(np.int8), "ms": np.float32(0.01), "mz": np.int8(0)}
    n = [h.make_node("QuantizeLinear", ["x", "xs", "xz"], ["q"]),
         h.make_node("QLinearConv", ["q", "xs", "xz", "k", "ks", "kz", "ys", "yz", "b"], ["r"]),
         h.make_node("QLinearMatMul", ["r", "ys", "yz", "m", "ms", "mz", "ys", "yz"], ["t"]),
         h.make_node("DequantizeLinear", ["t", "ys", "yz"], ["y"])]
    m, x = model(n, c, [1, 6, 9, 9]), f32(1, 6, 9, 9)
    s = ov_ir.simplify(m)
    assert not {"QLinearConv", "QLinearMatMul"} & {k.op_type for k in s.graph.node}
    np.testing.assert_allclose(run(s, x), run(m, x), atol=0.11)
    n = [h.make_node("DynamicQuantizeLinear", ["x"], ["q", "s", "z"]), h.make_node("MatMulInteger", ["q", "m", "z"], ["i"]),
         h.make_node("Cast", ["i"], ["f"], to=1), h.make_node("Mul", ["f", "s"], ["y"])]
    m, x = model(n, {"m": c["m"]}, [2, 7]), f32(2, 7)
    s = ov_ir.simplify(m)
    ov_ir.to_ir(s)
    np.testing.assert_allclose(run(s, x), run(m, x), atol=1e-3)


def test_old_opset():
    """Opset 3, as Caffe2 exported ResNet-50: Sum, and attributes that later opsets dropped."""
    n = [h.make_node("Conv", ["x", "k"], ["a"], pads=[1] * 4),
         h.make_node("BatchNormalization", ["a", "s", "b", "m", "v"], ["c"], is_test=1, consumed_inputs=[0, 0, 0, 1, 1]),
         h.make_node("Sum", ["c", "x"], ["y"])]
    c = {"k": f32(6, 6, 3, 3), "s": f32(6), "b": f32(6), "m": f32(6), "v": np.abs(f32(6)) + 1}
    m = model(n, c, [1, 6, 5, 5], opset=3)
    x = f32(1, 6, 5, 5)
    g = optimize.rewrite(m)
    ov_ir.to_ir(g.model)
    n[1] = h.make_node("BatchNormalization", ["a", "s", "b", "m", "v"], ["c"])
    np.testing.assert_allclose(run(g.model, x), run(model(n, c, [1, 6, 5, 5]), x), atol=1e-4)


def test_int8_weights_of_an_old_opset():
    """One scale a channel needs opset 13; Softmax kept what it meant in 11."""
    n = [h.make_node("MatMul", ["x", "k"], ["m"]), h.make_node("Softmax", ["m"], ["y"])]
    m, x = model(n, {"k": f32(6, 5)}, [2, 3, 6], opset=11), f32(2, 3, 6)
    g = optimize.int8_weights(optimize.rewrite(m), smallest=1)
    assert "DequantizeLinear" in kinds(g)
    np.testing.assert_allclose(run(g.model, x), run(m, x), atol=0.01)


def test_error_of_one_value():
    import onnx_npu

    class Blob:
        inputs = {"y": None}

        def __call__(self, x):
            return {"y": x["y"] + 0.05}

    reference = [{"y": np.float32([[v]])} for v in (0.0, 1.0)]
    assert abs(onnx_npu.error(Blob(), reference, reference) - 0.1) < 1e-6


def contrib(kind, *inputs, outputs=1, domain="com.microsoft", **attrs):
    """onnxruntime's own operator, and what lower.py makes of it. The first inputs are the graph's; a tuple is a constant."""
    names, fed, inits = [], {}, []
    for k, v in enumerate(inputs):
        names.append("" if v is None else "i%d" % k)
        if isinstance(v, tuple):
            inits.append(numpy_helper.from_array(np.asarray(v[0]), names[-1]))
        elif v is not None:
            fed[names[-1]] = np.asarray(v)
    outs = ["o%d" % k for k in range(outputs)]
    types = {o: T.FLOAT if not kind.startswith("QLinear") else T.UINT8 for o in outs}
    g = h.make_graph([h.make_node(kind, names, outs, domain=domain, **attrs)], "t",
                     [h.make_tensor_value_info(k, h.np_dtype_to_tensor_dtype(v.dtype), [d or "none" for d in v.shape]) for k, v in fed.items()],
                     [h.make_tensor_value_info(o, t, None) for o, t in types.items()], inits)
    m = h.make_model(g, opset_imports=[h.make_opsetid("", 17), h.make_opsetid("com.microsoft", 1)])
    m.ir_version = 9
    s = ov_ir.simplify(m, {"none": 0})
    assert not any(n.domain == "com.microsoft" for n in s.graph.node)
    ov_ir.to_ir(s)
    a, b = (ort.InferenceSession(k.SerializeToString(), providers=["CPUExecutionProvider"]) for k in (m, s))
    given = {i.name for i in b.get_inputs()}
    for u, v in zip(a.run(None, fed), b.run(None, {k: v for k, v in fed.items() if k in given})):
        np.testing.assert_allclose(v, u, atol=1 if u.dtype == np.uint8 else 2e-3 * max(1, np.abs(u).max()))


def tables(rows=40, size=16):
    t = np.outer(np.arange(rows), 100.0 ** (-np.arange(size // 2) / (size // 2)))
    return (np.cos(t).astype(np.float32),), (np.sin(t).astype(np.float32),)


@pytest.mark.parametrize("past", [0, 5])
@pytest.mark.parametrize("extra", [{}, dict(do_rotary=1), dict(do_rotary=1, rotary_interleaved=1), dict(local_window_size=3),
                                   dict(scale=0.2)])
def test_group_query_attention(past, extra):
    rows, heads, groups, size = 6, 4, 2, 16
    contrib("GroupQueryAttention", f32(1, rows, heads * size), f32(1, rows, groups * size), f32(1, rows, groups * size),
            f32(1, groups, past, size), f32(1, groups, past, size), (np.int32([past + rows - 1]),), (np.int32(past + rows),),
            *(tables() if extra.get("do_rotary") else ()), outputs=3, num_heads=heads, kv_num_heads=groups, **extra)


@pytest.mark.parametrize("interleaved", [0, 1])
def test_contrib_rotary(interleaved):
    contrib("RotaryEmbedding", f32(1, 6, 32), np.arange(3, 9, dtype=np.int64)[None], *tables(), interleaved=interleaved)
    contrib("RotaryEmbedding", f32(1, 4, 6, 16), np.int64([7]), *tables(), interleaved=interleaved)


@pytest.mark.parametrize("bits", [4, 8])
@pytest.mark.parametrize("zero", [False, True])
def test_packed_product(bits, zero):
    rows, cols, size = 5, 40, 32
    count = 2 * rows
    w = RNG.integers(0, 256, (rows, 2, size * bits // 8)).astype(np.uint8)
    points = RNG.integers(0, 256, count // (8 // bits)).astype(np.uint8)
    contrib("MatMulNBits", f32(1, 3, cols), (w,), (np.abs(f32(count)) / 10,), (points,) if zero else None, K=cols, N=rows, bits=bits,
            block_size=size)


def test_contrib_operators():
    x, y = f32(1, 6, 16), f32(1, 6, 16)
    contrib("SimplifiedLayerNormalization", 300 * x, (f32(16),), domain="", axis=-1, epsilon=1e-5)
    contrib("SkipSimplifiedLayerNormalization", x, y, (f32(16),), epsilon=1e-5)
    contrib("SkipLayerNormalization", x, y, (f32(16),), (f32(16),), epsilon=1e-5)
    for kind in ("Gelu", "FastGelu", "QuickGelu"):
        contrib(kind, x)
    contrib("BiasGelu", x, (f32(16),))
    contrib("FusedMatMul", x, y, transB=1, alpha=0.3)
    image, k, b = f32(1, 4, 9, 9), (f32(5, 4, 3, 3),), (f32(5),)
    contrib("FusedConv", image, k, b, activation="Relu")
    contrib("FusedConv", image, k, b, activation="Clip", activation_params=[-0.5, 0.7])
    contrib("FusedConv", image, k, b, activation="LeakyRelu", activation_params=[0.2])


def test_quantized_contrib_operators():
    p, q, out = (((np.float32(s),), (np.uint8(z),)) for s, z in ((0.03, 120), (0.05, 99), (0.08, 105)))
    a, b = (RNG.integers(0, 256, (1, 4, 6, 6)).astype(np.uint8) for _ in range(2))
    contrib("QLinearAdd", a, *p, b, *q, *out)
    contrib("QLinearMul", a, *p, b, *q, *out)
    contrib("QLinearGlobalAveragePool", a, *p, *q)
    contrib("QLinearAveragePool", a, *p, *q, kernel_shape=[2, 2], strides=[2, 2])
    contrib("QLinearSigmoid", a, *p, (np.float32(1 / 255),), (np.uint8(0),))
    contrib("QLinearLeakyRelu", a, *p, *q, alpha=0.1)
    contrib("QLinearConcat", (np.float32(0.08),), (np.uint8(105),), a, *p, b, *q, axis=1)


def test_squares_stay_in_range():
    """What the rewrites square is scaled first: fp16 ends at 65504."""
    m, x = nhwc_block(), 2000 * f32(1, 16, 14, 14)
    import onnx_npu
    data = [{"x": x}]
    g = optimize.rewrite(m, scales=onnx_npu.scales(data))
    np.testing.assert_allclose(run(g.model, x), run(m, x), rtol=1e-3, atol=1e-2)
    products = {n.output[0] for n in g.nodes if n.op_type == "Mul" and n.input[0] == n.input[1]}
    assert products and all(hi < 65504 for _, hi in onnx_npu.ranges(g, sorted(products), data, 100).values())
    plain = optimize.rewrite(m)
    products = {n.output[0] for n in plain.nodes if n.op_type == "Mul" and n.input[0] == n.input[1]}
    assert max(hi for _, hi in onnx_npu.ranges(plain, sorted(products), data, 100).values()) > 65504


def test_partial_shortcut():
    n = [h.make_node("Conv", ["x", "k"], ["a"]), h.make_node("Slice", ["a", "zero", "five", "one"], ["b"]),
         h.make_node("Slice", ["a", "five", "end", "one"], ["c"]), h.make_node("Add", ["b", "x"], ["d"]),
         h.make_node("Concat", ["d", "c"], ["y"], axis=1)]
    c = {"k": f32(8, 5, 1, 1), "zero": np.int64([0]), "five": np.int64([5]), "one": np.int64([1]), "end": np.int64([2 ** 62])}
    m, x = model(n, c, [1, 5, 6, 6]), f32(1, 5, 6, 6)
    g = optimize.rewrite(m)
    assert "Slice" not in kinds(g)
    np.testing.assert_allclose(run(g.model, x), run(m, x), atol=1e-5)
