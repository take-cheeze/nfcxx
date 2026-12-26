"""RoiAlign in C (host_roi.py) against onnxruntime's."""
import os
import sys

import numpy as np
import onnx
import pytest
from onnx import helper as h

pytest.importorskip("onnxruntime")
sys.path.insert(0, os.path.join(os.path.dirname(os.path.abspath(__file__)), ".."))
import host_roi  # noqa: E402
import split  # noqa: E402

built = pytest.mark.skipif(not host_roi.library(), reason="no C compiler")
F, I = onnx.TensorProto.FLOAT, onnx.TensorProto.INT64


def roialign(size, samples, half_pixel, opset=16, scale=0.5, **more):
    a = dict(output_height=size[0], output_width=size[1], sampling_ratio=samples, spatial_scale=scale, **more)
    if opset >= 16:
        a["coordinate_transformation_mode"] = "half_pixel" if half_pixel else "output_half_pixel"
    return h.make_node("RoiAlign", ["x", "b", "k"], ["y"], **a)


def model(nodes, outputs, opset=16):
    g = h.make_graph(nodes, "g", [h.make_tensor_value_info("x", F, [None] * 4), h.make_tensor_value_info("b", F, [None, 4]),
                                  h.make_tensor_value_info("k", I, [None])],
                     [h.make_tensor_value_info(o, t, None) for o, t in outputs.items()])
    return h.make_model(g, opset_imports=[h.make_opsetid("", opset)], ir_version=8)


def data(n, shape, seed=0):
    r = np.random.default_rng(seed)
    side = 2 * max(shape[2:])
    low = r.uniform(-8, side, (n, 2))  # outside too, and less than a pixel
    size = r.uniform(0, 1, (n, 2)) ** 3 * side
    return {"x": r.normal(size=shape).astype(np.float32), "b": np.concatenate([low, low + size], 1).astype(np.float32),
            "k": r.integers(0, shape[0], n)}


def compare(m, x, cut=True):
    whole, f = split.run(split.session(m), x), host_roi.hosted(m, split.session)
    assert (f.__name__ == "either") == cut
    got = f(x)
    assert list(got) == list(whole)
    for k, v in whole.items():
        assert got[k].dtype == v.dtype and got[k].shape == v.shape
        np.testing.assert_allclose(got[k], v, atol=1e-4, rtol=1e-5)


@built
@pytest.mark.parametrize("half_pixel", [False, True])
@pytest.mark.parametrize("size,samples,shape", [((7, 7), 2, (1, 256, 32, 32)), ((14, 14), 2, (1, 16, 20, 31)), ((3, 5), 1, (2, 5, 9, 17)),
                                                ((1, 1), 3, (3, 33, 1, 6)), ((2, 7), 4, (1, 1, 40, 8))])
def test_like_onnxruntime(size, samples, shape, half_pixel):
    compare(model([roialign(size, samples, half_pixel)], {"y": F}), data(60, shape))


@built
def test_opset_10_and_no_boxes():
    m = model([roialign((7, 7), 2, False, 10)], {"y": F}, 10)
    compare(m, data(30, (1, 8, 16, 16)))
    compare(m, data(0, (1, 8, 16, 16)))


@built
def test_between_other_nodes():
    """Values from before the cut that are read behind it, two RoiAligns of a map, one behind another"""
    m = model([h.make_node("Relu", ["x"], ["r"]), h.make_node("Shape", ["r"], ["s"]), roialign((4, 4), 2, True),
               h.make_node("RoiAlign", ["r", "b", "k"], ["z"], output_height=4, output_width=4, sampling_ratio=2),
               h.make_node("Add", ["y", "z"], ["w"]), h.make_node("ConstantOfShape", ["one"], ["zero"], value=h.make_tensor("v", I, [1], [0])),
               h.make_node("RoiAlign", ["w", "box", "zero"], ["last"], output_height=2, output_width=2, sampling_ratio=2)],
              {"last": F, "s": I, "r": F})
    m.graph.initializer.extend([onnx.numpy_helper.from_array(np.int64([1]), "one"),
                                onnx.numpy_helper.from_array(np.float32([[0, 0, 3, 3]]), "box")])
    compare(m, data(20, (1, 6, 12, 12)))


@built
def test_boxes_that_are_not_numbers():
    x = data(5, (1, 4, 8, 8))
    x["b"][2, 1] = np.inf
    with pytest.raises(host_roi.Unfit):
        host_roi.align(x["x"], x["b"], x["k"], (2, 2), 2)
    m = model([roialign((2, 2), 2, True)], {"y": F})
    with pytest.raises(Exception, match="finite"):  # what onnxruntime says
        host_roi.hosted(m, split.session)(x)


def test_left_to_onnxruntime(monkeypatch):
    x = data(9, (1, 4, 16, 16))
    compare(model([roialign((3, 3), 0, True)], {"y": F}), x, cut=False)  # as many samples as the box is large
    compare(model([roialign((3, 3), 2, True, mode="max")], {"y": F}), x, cut=False)
    monkeypatch.setattr(host_roi, "library", lambda: None)
    compare(model([roialign((3, 3), 2, True)], {"y": F}), x, cut=False)


def test_no_compiler(monkeypatch, tmp_path):
    monkeypatch.setenv("XDG_CACHE_HOME", str(tmp_path))
    monkeypatch.setenv("CC", "/no/such/compiler")
    assert host_roi.library.__wrapped__() is None
