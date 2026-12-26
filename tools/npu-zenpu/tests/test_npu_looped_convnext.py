"""looped_convnext/export.py: the NPU's form computes what the plain one does, on a small random network."""
import json
import math
import os
import struct
import sys
import xml.etree.ElementTree as ET

import numpy as np
import pytest

HERE = os.path.dirname(os.path.abspath(__file__))
sys.path[:0] = [os.path.join(HERE, "..", "looped_convnext"), os.path.join(HERE, "..")]
import export  # noqa: E402
import ov_ir  # noqa: E402

ort = pytest.importorskip("onnxruntime")
DEPTHS, REPEATS, WIDTHS = [1, 2, 1, 1], [2, 1, 3, 2], [4, 6, 8, 10]


@pytest.fixture(autouse=True)
def widths(monkeypatch):  # the small network's stages 1 and 2 take the forms of the real one's
    monkeypatch.setattr(export, "DPU_NORM", tuple(WIDTHS[:2]))
    monkeypatch.setattr(export, "U8_GRN", (WIDTHS[0], WIDTHS[2]))
    monkeypatch.setattr(export, "FREEZE", tuple(WIDTHS[:2]))
    monkeypatch.setattr(export, "U8_NORM", (WIDTHS[1], WIDTHS[2]))


@pytest.fixture(scope="module")
def weights():
    r = np.random.default_rng(0)
    w = {}

    def put(name, *shape, scale=0.3):
        w[name] = (r.standard_normal(shape) * scale).astype(np.float32)

    def norm(name, c):
        put(name + ".weight", c)
        w[name + ".weight"] += 1
        put(name + ".bias", c)

    def layer(name, *shape):
        put(name + ".weight", *shape)
        put(name + ".bias", shape[0])

    layer("stem.0", WIDTHS[0], 3, 4, 4)
    norm("stem.1", WIDTHS[0])
    for s, (d, c) in enumerate(zip(DEPTHS, WIDTHS)):
        if s:
            norm("features.%d.0" % (2 * s - 1), WIDTHS[s - 1])
            layer("features.%d.1" % (2 * s - 1), c, WIDTHS[s - 1], 2, 2)
        for i in range(d):
            p = "features.%d.stage.%d." % (2 * s, i)
            layer(p + "dwconv", c, 1, 7, 7)
            norm(p + "norm", c)
            layer(p + "pwconv1", 4 * c, c)
            layer(p + "pwconv2", c, 4 * c)
            put(p + "grn.gamma", 1, 1, 1, 4 * c)
            put(p + "grn.beta", 1, 1, 1, 4 * c)
    norm("head_norm", WIDTHS[-1])
    layer("head", 5, WIDTHS[-1])
    return w


def run(m, x):
    return ort.InferenceSession(m.SerializeToString()).run(None, {"image": x})[0].reshape(-1)


IMAGE = np.random.default_rng(1).standard_normal((1, 3, 224, 224)).astype(np.float32)


def test_forms_agree(weights):
    plain = run(export.classifier(DEPTHS, REPEATS, weights, plain=True), IMAGE)
    assert np.abs(run(export.classifier(DEPTHS, REPEATS, weights), IMAGE) - plain).max() < 1e-4 * np.abs(plain).max()
    ranges = export.calibrate(DEPTHS, REPEATS, weights, [IMAGE], percentile=100)
    blocks = [d * r for d, r in zip(DEPTHS, REPEATS)]
    assert len(ranges) == sum(blocks) + blocks[1] + blocks[2] + blocks[0] + blocks[2]  # one a pass
    best = run(export.classifier(DEPTHS, REPEATS, weights, int8=True, ranges=ranges), IMAGE)
    assert 0 < np.abs(best - plain).max() < 0.1 * np.abs(plain).max()


def test_freeze(weights):
    """A GRN frozen at the image's own Nx changes nothing; only stages 1 and 2 are."""
    frozen = export.freeze(DEPTHS, REPEATS, weights, [IMAGE])
    assert {k.split(".")[1] for k in frozen} == {"0", "2"} and len(frozen) == 4
    m = export.classifier(DEPTHS, REPEATS, weights, frozen=frozen)
    plain = run(export.classifier(DEPTHS, REPEATS, weights, plain=True), IMAGE)
    assert np.abs(run(m, IMAGE) - plain).max() < 1e-4 * np.abs(plain).max()
    ranges = export.calibrate(DEPTHS, REPEATS, weights, [IMAGE], percentile=100, frozen=frozen)
    assert sum(".gelu@" in k for k in ranges) == 4
    best = run(export.classifier(DEPTHS, REPEATS, weights, int8=True, ranges=ranges, frozen=frozen), IMAGE)
    assert 0 < np.abs(best - plain).max() < 0.1 * np.abs(plain).max()
    kept = export.freeze(DEPTHS, REPEATS, weights, [IMAGE], ["0.0@1"])
    assert set(frozen) - set(kept) == {"features.0.stage.0.grn@1"}


def test_constant_layernorm(weights, tmp_path):
    """What the constants compute, written out with numpy for one block of its own; and a file of distil.py builds."""
    frozen = export.freeze(DEPTHS, REPEATS, weights, [IMAGE])
    r = np.random.default_rng(3)
    scales = {k: r.uniform(0.5, 2, len(weights[k.split("grn@")[0] + "norm.weight"])).astype(np.float32) for k in frozen}
    np.savez(tmp_path / "d.npz", **{"w:" + k: v for k, v in weights.items()}, **{"n:" + k: v for k, v in frozen.items()},
             **{"s:" + k: v for k, v in scales.items()})
    w, f, s = export.load_distilled(str(tmp_path / "d.npz"))
    assert set(w) == set(weights) and set(f) == set(s) == set(frozen)
    b = export.Builder(frozen=f, scales=s)
    x = r.standard_normal((1, WIDTHS[0], 56, 56)).astype(np.float32)
    out = b.block("x", "features.0.stage.0.", w, 56)
    made = {n.op_type for n in b.nodes}
    assert made == {"Conv", "Gelu", "Add"}
    h = export.h
    inits = [export.numpy_helper.from_array(np.ascontiguousarray(a), k) for k, a in b.inits.items()]
    m = h.make_model(h.make_graph(b.nodes, "b", [h.make_tensor_value_info("x", 1, x.shape)],
                                  [h.make_tensor_value_info(out, 1, None)], inits), opset_imports=[h.make_opsetid("", 20)])
    m.ir_version = 9
    got = ort.InferenceSession(m.SerializeToString()).run(None, {"x": x})[0]
    p, key = "features.0.stage.0.", "features.0.stage.0.grn@0"
    pad = np.pad(x[0], ((0, 0), (3, 3), (3, 3)))
    y = np.stack([sum(pad[c, i:i + 56, j:j + 56] * w[p + "dwconv.weight"][c, 0, i, j] for i in range(7) for j in range(7))
                  for c in range(WIDTHS[0])], -1) + w[p + "dwconv.bias"]
    y = (y - y.mean(-1, keepdims=True)) * s[key] * w[p + "norm.weight"] + w[p + "norm.bias"]
    y = y @ w[p + "pwconv1.weight"].T + w[p + "pwconv1.bias"]
    y = y * 0.5 * (1 + np.vectorize(math.erf)(y / 2 ** 0.5))
    y = y * (1 + w[p + "grn.gamma"].reshape(-1) * f[key]) + w[p + "grn.beta"].reshape(-1)
    want = x[0].transpose(1, 2, 0) + y @ w[p + "pwconv2.weight"].T + w[p + "pwconv2.bias"]
    assert np.abs(got[0].transpose(1, 2, 0) - want).max() < 1e-3 * np.abs(want).max()


def test_passes_share_weights(weights):
    names = lambda repeats: {i.name for i in export.classifier(DEPTHS, repeats, weights, int8=True).graph.initializer}  # noqa: E731
    assert names(REPEATS) == names([1, 1, 1, 1])
    assert not np.allclose(run(export.classifier(DEPTHS, REPEATS, weights), IMAGE),
                           run(export.classifier(DEPTHS, [1, 1, 1, 1], weights), IMAGE))


def test_no_last_stage(weights):
    """LC-A and LC-F: the head reads stage 3."""
    w = dict(weights)
    r = np.random.default_rng(2)
    w["head_norm.weight"], w["head_norm.bias"] = np.ones(8, np.float32), np.zeros(8, np.float32)
    w["head.weight"] = r.standard_normal((5, 8)).astype(np.float32)
    a, b = (run(export.classifier([1, 2, 1, 0], [2, 1, 3, 0], w, plain=p), IMAGE) for p in (True, False))
    assert np.abs(a - b).max() < 1e-4 * np.abs(a).max()


def test_ir(weights):
    text, _, _ = ov_ir.to_ir(export.classifier(DEPTHS, REPEATS, weights, plain=True), 10, 10)
    kinds = [layer.get("type") for layer in ET.fromstring(text).find("layers")]
    blocks = sum(d * r for d, r in zip(DEPTHS, REPEATS))
    assert kinds.count("Gelu") == kinds.count("ReduceL2") == blocks
    assert kinds.count("MVN") == blocks + 5  # stem, three downsamples, head


def test_load(tmp_path):
    a = np.arange(6, dtype=np.float32).reshape(2, 3)
    head = json.dumps({"__metadata__": {}, "x": {"dtype": "F32", "shape": [2, 3], "data_offsets": [0, 24]}}).encode()
    (tmp_path / "model.safetensors").write_bytes(struct.pack("<Q", len(head)) + head + a.tobytes())
    cfg = {"stage_depths": [1], "stage_repeats": [2], "convnext_version": 2, "midloop": 0}
    (tmp_path / "config.json").write_text(json.dumps({"model_config": cfg}))
    d, r, w = export.load(str(tmp_path))
    assert (d, r) == ([1], [2]) and np.array_equal(w["x"], a)
    cfg["midloop"] = 1
    (tmp_path / "config.json").write_text(json.dumps({"model_config": cfg}))
    with pytest.raises(NotImplementedError):
        export.load(str(tmp_path))
