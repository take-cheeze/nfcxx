"""pad.py: a padded graph gives what the model gives at each size."""
import os
import sys

import numpy as np
import onnx
import pytest
from onnx import TensorProto as T
from onnx import helper as h
from onnx import numpy_helper

sys.path.insert(0, os.path.join(os.path.dirname(__file__), ".."))
import onnx_npu  # noqa: E402
import pad  # noqa: E402

rng = np.random.default_rng(0)


def f32(*shape):
    return rng.normal(size=shape).astype(np.float32)


def model(nodes, shape, consts={}, outputs=1, opset=17, inputs=None):
    """nodes: (operator, inputs, outputs, attributes); y, y1, ... are the outputs"""
    ins = inputs or {"x": shape}
    g = h.make_graph([h.make_node(k, i.split(), o.split(), **a) for k, i, o, a in nodes], "g",
                     [h.make_tensor_value_info(n, T.FLOAT, s) for n, s in ins.items()],
                     [h.make_tensor_value_info("y%s" % (i or ""), T.FLOAT, None) for i in range(outputs)],
                     [numpy_helper.from_array(np.asarray(v), k) for k, v in consts.items()])
    return h.make_model(g, opset_imports=[h.make_opsetid("", opset)], ir_version=8)


def arrays(p, at):
    return {n: f32(*(int(pad.valid(a, at).sum()) for a in axes)) for n, axes in p.inputs.items()}


def compare(m, bounds, dims=None, tolerance=1e-5):
    p = pad.padded(m, bounds, dims)
    whole, own = onnx_npu.session(p.model), onnx_npu.session(m)
    for k in range(6):
        at = {s: int(rng.integers(1, len(v))) if k else len(v) - 1 for s, v in p.sizes.items()}
        x = arrays(p, at)
        assert p.at(x) == at
        fed = p.feed(x)
        got = dict(zip(p.outputs, whole.run(list(p.outputs), {i.name: fed[i.name] for i in whole.get_inputs()})))
        for name, want in zip(p.outputs, own.run(list(p.outputs), x)):
            have = p.crop(name, got[name], at)
            assert have.shape == want.shape
            np.testing.assert_allclose(have, want, tolerance, 10 * tolerance, err_msg="%s at %s" % (name, at))
            assert np.array_equal(np.isnan(p.spread(name, want, at)).sum(), got[name].size - want.size)
    return p


SEQ, IMAGE = [1, "n", 8], [1, 4, "h", "w"]
N, HW = {"n": 12}, {"h": (32, 8), "w": (48, 8)}
w = f32(6, 4, 3, 3)
CASES = {
    "softmax": ([("Softmax", "x", "y", dict(axis=1))], SEQ, {}, N),
    "attention": ([("MatMul", "x q", "a", {}), ("Transpose", "x", "t", dict(perm=[0, 2, 1])), ("MatMul", "a t", "s", {}),
                   ("Softmax", "s", "p", {}), ("MatMul", "p x", "y", {})], SEQ, dict(q=f32(8, 8)), N),
    "linear attention": ([("Transpose", "x", "t", dict(perm=[0, 2, 1])), ("MatMul", "t x", "y", {})], SEQ, {}, N),
    "heads": ([("Reshape", "x s", "a", {}), ("Transpose", "a", "t", dict(perm=[0, 2, 1, 3])),
               ("Softmax", "t", "y", dict(axis=2))], SEQ, dict(s=np.int64([1, -1, 2, 4])), N),
    "means": ([("ReduceMean", "x", "y", dict(axes=[1])), ("ReduceMean", "x", "y1", dict(axes=[1, 2], keepdims=0)),
               ("ReduceMax", "x", "y2", dict(axes=[1])), ("ReduceMin", "x", "y3", dict(axes=[1])),
               ("ReduceL2", "x", "y4", dict(axes=[1])), ("ReduceSum", "x o", "y5", {})], SEQ, dict(o=np.int64([1])), N, 6),
    "last": ([("Gather", "x i", "y", dict(axis=1)), ("Slice", "x a b o", "y1", {}), ("Gather", "x j", "y2", dict(axis=1))], SEQ,
             dict(i=np.int64(-1), a=np.int64([-1]), b=np.int64([99]), o=np.int64([1]), j=np.int64([0])), N, 3),
    "shifted": ([("Slice", "x a b o", "l", {}), ("Slice", "x z a o", "r", {}), ("Sub", "l r", "d", {}),
                 ("ReduceMean", "d", "y", dict(axes=[1]))], SEQ,
                dict(a=np.int64([1]), b=np.int64([99]), z=np.int64([0]), o=np.int64([1])), {"n": (12, 2)}),
    "class token": ([("Concat", "c x", "t", dict(axis=1)), ("Softmax", "t", "s", dict(axis=1)), ("Mul", "s t", "y", {}),
                     ("Slice", "y o e o", "y1", {})], SEQ, dict(c=f32(1, 1, 8), o=np.int64([1]), e=np.int64([99])), N, 2),
    "positions": ([("Shape", "x", "s", {}), ("Gather", "s o", "n", {}), ("Slice", "t z n o", "p", {}), ("Add", "x p", "y", {})],
                  SEQ, dict(o=np.int64([1]), z=np.int64([0]), t=f32(1, 64, 8)), N),
    "LSTM": ([("Transpose", "x", "t", dict(perm=[1, 0, 2])), ("LSTM", "t w r", "y y1", dict(hidden_size=5))], SEQ,
             dict(w=f32(1, 20, 8), r=f32(1, 20, 5)), N, 2),
    "GRU": ([("Transpose", "x", "t", dict(perm=[1, 0, 2])), ("GRU", "t w r", "y y1", dict(hidden_size=5))], SEQ,
            dict(w=f32(1, 15, 8), r=f32(1, 15, 5)), N, 2),
    "convolutions": ([("Conv", "x w", "a", dict(pads=[1] * 4, strides=[2, 2])), ("Relu", "a", "b", {}),
                      ("Conv", "b v", "c", dict(pads=[2] * 4, dilations=[2, 2])), ("GlobalAveragePool", "c", "y", {})],
                     IMAGE, dict(w=w, v=f32(4, 6, 3, 3)), HW),
    "same padding": ([("Conv", "x w", "y", dict(auto_pad="SAME_UPPER", strides=[2, 2]))], IMAGE, dict(w=w), HW),
    "biased": ([("Conv", "x w b", "a", dict(pads=[1] * 4)), ("Conv", "a v", "y", dict(pads=[1] * 4))], IMAGE,
               dict(w=w, b=f32(6), v=f32(4, 6, 3, 3)), HW),
    "batch norm": ([("Conv", "x w", "c", {}), ("BatchNormalization", "c s b m v", "n", {}), ("GlobalMaxPool", "n", "y", {})],
                   IMAGE, dict(w=w, s=f32(6), b=f32(6), m=f32(6), v=abs(f32(6))), HW),
    "LRN": ([("LRN", "x", "n", dict(size=3)), ("GlobalAveragePool", "n", "y", {})], IMAGE, {}, HW),
    "upsampled": ([("ConvTranspose", "x w", "a", dict(strides=[2, 2], pads=[1] * 4, output_padding=[1, 1])),
                   ("GlobalAveragePool", "a", "y", {}), ("Identity", "a", "y1", {})], IMAGE, dict(w=f32(4, 6, 3, 3)), HW, 2),
    "pools": ([("MaxPool", "x", "y", dict(kernel_shape=[3, 3], strides=[2, 2], pads=[1] * 4)),
               ("AveragePool", "x", "y1", dict(kernel_shape=[3, 3], strides=[2, 2], pads=[1] * 4)),
               ("AveragePool", "x", "y2", dict(kernel_shape=[3, 3], strides=[2, 2], pads=[1] * 4, count_include_pad=1)),
               ("AveragePool", "x", "y3", dict(kernel_shape=[2, 2], strides=[2, 2], ceil_mode=1))], IMAGE, {}, HW, 4),
    "pools behind each other": ([("MaxPool", "x", "a", dict(kernel_shape=[3, 3], strides=[2, 2], pads=[1] * 4)),
                                 ("Conv", "a u", "b", {}),
                                 ("MaxPool", "b", "y", dict(kernel_shape=[3, 3], strides=[1, 1], pads=[1] * 4)),
                                 ("Relu", "b", "c", {}), ("Concat", "c c", "d", dict(axis=1)),
                                 ("MaxPool", "d", "y1", dict(kernel_shape=[2, 2], strides=[2, 2]))],
                                IMAGE, dict(u=-9 * abs(f32(4, 4, 1, 1))), HW, 2),
    "uneven pools": ([("AveragePool", "x", "y", dict(kernel_shape=[3, 3], strides=[2, 2], ceil_mode=1)),
                      ("MaxPool", "x", "y1", dict(kernel_shape=[3, 3], strides=[2, 2], ceil_mode=1))], IMAGE, {},
                     {"h": 11, "w": 14}, 2),
    "resized": ([("Resize", "x  s", "y", dict(mode="nearest", coordinate_transformation_mode="asymmetric",
                                              nearest_mode="floor"))], IMAGE, dict(s=np.float32([1, 1, 2, 2])), HW),
    "bilinear": ([("Resize", "x  s", "y", dict(mode="linear"))], IMAGE, dict(s=np.float32([1, 1, 2, 2])), HW),
    "pads": ([("Pad", "x p", "y", dict(mode="reflect")), ("Pad", "x p", "y1", dict(mode="edge")), ("Pad", "x p v", "y2", {})],
             IMAGE, dict(p=np.int64([0, 0, 1, 2, 0, 0, 2, 1]), v=np.float32(3)), HW, 3),
    "instance norm": ([("InstanceNormalization", "x s b", "y", {})], IMAGE, dict(s=f32(4), b=f32(4)), HW),
    "loud group norm": ([("Mul", "x k", "a", {}), ("Reshape", "a one", "b", {}), ("InstanceNormalization", "b s z", "c", {}),
                         ("Shape", "x", "to", {}), ("Reshape", "c to", "y", {})], IMAGE,
                        dict(k=np.float32(900), one=np.int64([1, 1, -1]), s=np.float32([1]), z=np.float32([0])), HW),
    "tokens": ([("Reshape", "x s", "a", {}), ("Transpose", "a", "t", dict(perm=[0, 2, 1])), ("Softmax", "t", "p", dict(axis=1)),
                ("Mul", "p t", "m", {}), ("ReduceSum", "m o", "y", {}), ("Identity", "p", "y1", {})], IMAGE,
               dict(s=np.int64([1, 4, -1]), o=np.int64([1])), HW, 2),
}


def case(name):
    """The case behind a sum, which leaves something in the padding"""
    nodes, shape, consts, bounds, *outputs = CASES[name]
    nodes = [("Add", "x two", "x+", {})] + [(k, " ".join("x+" if j == "x" else j for j in i.split(" ")), o, a)
                                             for k, i, o, a in nodes]
    m = model(nodes, shape, dict(consts, two=np.float32(2)), *outputs)
    for n in m.graph.node:
        if n.op_type == "Resize":  # an empty input, which split() drops
            del n.input[:]
            n.input.extend(["x+", "", "s"])
    return m, bounds


@pytest.mark.parametrize("name", CASES)
def test_same_as_at_its_own_size(name):
    compare(*case(name))


def windows():
    """Swin's: an image as windows of 8 x 8, a softmax in each"""
    at = [("Shape", "x", "s", {})] + [("Gather", "s i%d" % d, k, {}) for d, k in ((2, "h"), (3, "w"))]
    at += [("Div", k + " eight", k + "n", {}) for k in "hw"]
    at += [("Concat", "one four hn eight wn eight", "to", dict(axis=0)), ("Reshape", "x to", "a", {}),
           ("Transpose", "a", "b", dict(perm=[0, 2, 4, 1, 3, 5])), ("Reshape", "b flat", "c", {}),
           ("Softmax", "c", "d", {}), ("ReduceMean", "d", "y", dict(axes=[0]))]
    return model(at, IMAGE, dict(i2=np.int64([2]), i3=np.int64([3]), eight=np.int64([8]), one=np.int64([1]), four=np.int64([4]),
                                 flat=np.int64([-1, 4, 64])))


def test_windows_of_an_image():
    compare(windows(), HW)


def test_a_past_and_a_prompt():
    """Two dimensions behind each other, a causal mask over both that is a constant, and the grown past as an output"""
    nodes = [("Concat", "past x", "y1", dict(axis=1)), ("Transpose", "y1", "t", dict(perm=[0, 2, 1])), ("MatMul", "x t", "s", {}),
             ("Shape", "y1", "a", {}), ("Shape", "x", "b", {}), ("Gather", "a one", "total", {}), ("Gather", "b one", "new", {}),
             ("Sub", "total new", "old", {}), ("Concat", "new total", "size", dict(axis=0)),
             ("ConstantOfShape", "size", "ones", dict(value=numpy_helper.from_array(np.float32([-1e4])))),
             ("Add", "old one", "k", {}), ("Squeeze", "k", "k0", {}), ("Trilu", "ones k0", "mask", {}),
             ("Add", "s mask", "m", {}), ("Softmax", "m", "p", {}), ("MatMul", "p y1", "y", {})]
    m = model(nodes, None, dict(one=np.int64([1])), 2, inputs={"past": [1, "p", 8], "x": SEQ})
    p = compare(m, {"n": 5, "p": 9}, tolerance=1e-4)
    x = {"past": f32(1, 0, 8), "x": f32(1, 3, 8)}  # the first call has no past
    assert p.crop("y1", np.zeros((1, 14, 8)), p.at(x)).shape == (1, 3, 8)


REFUSED = {
    "one size in the file": ([("Reshape", "x s", "y", {})], IMAGE, dict(s=np.int64([1, 4, 32 * 48])), HW),
    "a table for each size": ([("Shape", "x", "s", {}), ("Gather", "s o", "n", {}), ("Cast", "n", "f", dict(to=1)),
                               ("Mul", "x f", "y", {})], SEQ, dict(o=np.int64(1)), N),
    "backwards": ([("Transpose", "x", "t", dict(perm=[1, 0, 2])),
                   ("LSTM", "t w r", "y", dict(hidden_size=5, direction="reverse"))], SEQ, dict(w=f32(1, 20, 8), r=f32(1, 20, 5)),
                  N),
    "same padding of any size": ([("Conv", "x w", "y", dict(auto_pad="SAME_UPPER", strides=[2, 2]))], IMAGE, dict(w=w),
                                 {"h": 32, "w": 48}),
    "no rule": ([("TopK", "x k", "y y1", dict(axis=2))], IMAGE, dict(k=np.int64([2])), HW, 2),
}


@pytest.mark.parametrize("name", REFUSED)
def test_refused_rather_than_wrong(name):
    nodes, shape, consts, bounds, *outputs = REFUSED[name]
    with pytest.raises(pad.Unsupported):
        pad.padded(model(nodes, shape, consts, *outputs), bounds)


def test_sizes():
    p = pad.padded(model([("Relu", "x", "y", {})], IMAGE), HW)
    with pytest.raises(ValueError, match="8 to 32 by 8"):
        p.feed({"x": f32(1, 4, 12, 16)})
    with pytest.raises(ValueError, match="there are h, w"):
        pad.padded(model([("Relu", "x", "y", {})], IMAGE), {"height": 32})


def test_named_dimensions_and_what_is_stored(tmp_path):
    m = model([("GlobalAveragePool", "x", "y", {})], [1, 4, 16, 16])
    p = pad.padded(m, HW, {"x": IMAGE})
    p.dump(str(tmp_path / "p.json"))
    q = pad.Padded.load(str(tmp_path / "p.json"))
    x = {"x": f32(1, 4, 8, 40)}
    a, b = p.feed(x), q.feed(x)
    assert set(a) == set(b) and all(np.array_equal(a[k], b[k]) for k in a)
    y = q.run(lambda f: dict(zip(["y"], onnx_npu.session(p.model).run(["y"], f))), x)["y"]
    np.testing.assert_allclose(y, x["x"].mean((2, 3), keepdims=True), 1e-5, 1e-6)


def test_references_of_samples_at_the_bound(tmp_path):
    m = model([("Softmax", "x", "y", dict(axis=1))], SEQ)
    onnx.save(m, str(tmp_path / "m.onnx"))
    p = pad.padded(m, N)
    full = f32(1, 12, 8)
    names, data, ref = onnx_npu.references(str(tmp_path / "m.onnx"), [{"x": full, "n": np.int64(5)}], padded=p)
    assert names == ["y"] and set(data[0]) == set(p.inputs) | set(p.extra)
    assert np.isnan(ref[0]["y"][:, 5:]).all() and np.allclose(ref[0]["y"][:, :5].sum(1), 1)
