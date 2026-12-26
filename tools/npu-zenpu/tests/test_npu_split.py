"""split.py: a model whose data decides sizes gives the same cut into parts, whatever part runs where."""
import os
import sys

import numpy as np
import onnx
import pytest
from onnx import TensorProto as T
from onnx import helper as h
from onnx import numpy_helper

sys.path.insert(0, os.path.join(os.path.dirname(__file__), ".."))
import split  # noqa: E402

rng = np.random.default_rng(0)


def f32(*shape):
    return rng.normal(size=shape).astype(np.float32)


def detector():
    """Features, the rows that score above 0 (as many as there are), a head for each, scattered back to their places"""
    nodes = [("Conv", "x w", "f", dict(pads=[1] * 4)), ("Relu", "f", "g", {}), ("Conv", "g v", "s", {}),
             ("Reshape", "s flat", "score", {}), ("Transpose", "g", "t", dict(perm=[0, 2, 3, 1])), ("Reshape", "t rows", "r", {}),
             ("Greater", "score zero", "b", {}), ("NonZero", "b", "nz", {}), ("Squeeze", "nz", "index", {}),
             ("Gather", "r index", "picked", {}), ("MatMul", "picked a", "h", {}), ("Relu", "h", "i", {}),
             ("MatMul", "i c", "y", {}), ("Shape", "y", "ys", {}), ("Reshape", "index column", "k", {}),
             ("Expand", "k ys", "every", {}), ("ScatterElements", "blank every y", "back", dict(axis=0))]
    consts = dict(w=f32(8, 3, 3, 3), v=f32(1, 8, 1, 1), flat=np.int64([-1]), rows=np.int64([-1, 8]), zero=np.float32(0),
                  a=f32(8, 32), c=f32(32, 5), column=np.int64([-1, 1]), blank=np.zeros((64, 5), np.float32))
    g = h.make_graph([h.make_node(k, i.split(), [o], **a) for k, i, o, a in nodes], "g",
                     [h.make_tensor_value_info("x", T.FLOAT, [1, 3, 8, 8])],
                     [h.make_tensor_value_info("y", T.FLOAT, None), h.make_tensor_value_info("back", T.FLOAT, None)],
                     [numpy_helper.from_array(v, k) for k, v in consts.items()])
    return h.make_model(g, opset_imports=[h.make_opsetid("", 13)], ir_version=8)


def same(s, m, x):
    want, got = split.run(split.session(m), x), s(x)
    for k, w in want.items():
        assert got[k].shape == w.shape
        np.testing.assert_allclose(got[k], w, 1e-4, 1e-5)


def on_the_npu(s):
    """The padded graphs in onnxruntime, for the NPU"""
    for p in s.parts:
        if p.padded:
            own = split.session(p.padded.model)
            p.graph = lambda fed, own=own: split.run(own, fed)


@pytest.fixture(scope="module")
def cut():
    m = detector()
    s = split.split(m, [{"x": f32(1, 3, 8, 8)} for _ in range(3)], least=1000, log=lambda t: None)
    on_the_npu(s)
    return m, s


def test_parts(cut):
    _, s = cut
    assert [p.padded is not None for p in s.parts] == [True, False, True, False]
    kinds = [[n.op_type for n in p.model.graph.node] for p in s.parts]
    assert "NonZero" in kinds[1] and kinds[2] == ["MatMul", "Relu", "MatMul"]
    assert "ScatterND" in kinds[3] and "ScatterElements" not in kinds[3]


def test_same_result_for_any_count(cut):
    m, s = cut
    for _ in range(6):
        same(s, m, {"x": f32(1, 3, 8, 8)})
        assert not any(p.beyond for p in s.parts)


def test_more_than_the_bound_runs_on_the_host():
    m, few = detector(), f32(1, 3, 8, 8)
    s = split.split(m, [{"x": few}, {"x": f32(1, 3, 8, 8)}], {"n0": 4}, 1000, lambda t: None)
    on_the_npu(s)
    same(s, m, {"x": few})
    assert s.parts[2].beyond and not s.parts[0].beyond


def test_a_count_that_all_samples_share():
    """pads nothing, so another count must not pass for it"""
    m, x = detector(), f32(1, 3, 8, 8)
    s = split.split(m, [{"x": x}, {"x": x}], least=1000, log=lambda t: None)
    on_the_npu(s)
    same(s, m, {"x": x})
    assert not s.parts[2].beyond
    for _ in range(4):
        same(s, m, {"x": f32(1, 3, 8, 8)})
    assert s.parts[2].beyond


def test_too_little_work_stays_on_the_host():
    m = detector()
    s = split.split(m, [{"x": f32(1, 3, 8, 8)}], log=lambda t: None)
    assert [p.padded for p in s.parts] == [None]
    same(s, m, {"x": f32(1, 3, 8, 8)})


def test_stored(cut, tmp_path):
    m, s = cut
    s.save(str(tmp_path), [b"blob" if p.padded else None for p in s.parts])
    models = {str(k): p.padded.model for k, p in enumerate(s.parts) if p.padded}

    def graph(path):
        own = split.session(models[os.path.basename(path).split(".")[0]])
        return lambda fed: split.run(own, fed)
    same(split.Split.load(str(tmp_path), graph), m, {"x": f32(1, 3, 8, 8)})


def test_rows_only_where_the_index_is_one_for_a_row():
    m = detector()
    for n in m.graph.node:
        if n.op_type == "ScatterElements":
            n.input[1] = "other"
    m.graph.initializer.append(numpy_helper.from_array(np.int64([[0, 1, 2, 3, 4]]), "other"))
    before = onnx.ModelProto.FromString(m.SerializeToString())
    assert split.rows(m, {}) == 0 and m == before
