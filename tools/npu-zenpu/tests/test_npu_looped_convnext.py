"""looped_convnext/export.py: the NPU's form computes what the plain one does, on a small random network."""
import json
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
