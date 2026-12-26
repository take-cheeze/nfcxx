"""``tools/axera/linear_gen.py`` against native Pulsar2 builds (no Docker, no device).

``data/linear_gen_natives.json.gz`` holds, for 121 native builds of
``MatMul(x [1, k], w [k, n])`` with 577 <= k <= 1120, the calibration Pulsar2
chose and SHA-256 of each decompressed queue, of ``npu_params``, of the blob's
fields and of the model without the blob (``linear_sweep.py fixture``). The
weights are regenerated from the build's seed.
"""

import gzip
import json
import os
import sys

import numpy as np
import pytest

HERE = os.path.dirname(os.path.abspath(__file__))
AXERA = os.path.join(HERE, "..")
sys.path.insert(0, AXERA)

import graph_stitch as gs
import linear_gen as lg
import linear_sweep as ls
import misc_op_record_emit as mre
import short_unit_codec as suc

with gzip.open(os.path.join(HERE, "data", "linear_gen_natives.json.gz")) as f:
    NATIVES = json.load(f)
BUILT = [e for e in NATIVES if not e.get("refused")]
CAL = ("s_x", "zp_x", "s_y", "zp_y")


def _id(e):
    return f"k{e['k']}n{e['n']}s{e['seed']}"


def test_fixture_covers_the_range():
    assert len(NATIVES) == 121 and len(BUILT) == 120
    ks = {e["k"] for e in BUILT}
    assert min(ks) == 577 and max(ks) == 1120
    assert any(e["k"] % 32 for e in BUILT) and any(e["n"] % 32 for e in BUILT)
    assert any(e["n"] > 1024 for e in BUILT) and any(e["k"] > 1024 for e in BUILT)
    assert any(-(-e["n"] // 32) % 2 for e in BUILT) and any(e["n"] <= 32 for e in BUILT)
    assert sum(e["file_equal"] for e in BUILT) == 35


@pytest.mark.parametrize("e", BUILT, ids=_id)
def test_generated_model_equals_the_native_build(e):
    w = ls.weights(e["k"], e["n"], e["seed"])
    got = lg.build_model(w, *(e[c] for c in CAL), slot_table=e["slot_table"])
    d = ls.describe(got)
    for field in ("segs", "params", "rest", "blob"):
        assert d[field] == e[field], field
    if e["file_equal"]:
        assert d["file"] == e["file"]


def test_slot_table_order_is_the_only_free_choice():
    e = next(e for e in BUILT if (e["k"], e["n"]) == (768, 192))
    w = ls.weights(768, 192, e["seed"])
    plain = ls.describe(lg.build_model(w, *(e[c] for c in CAL)))
    assert plain["segs"][1:] == e["segs"][1:]
    assert sorted(plain["slot_table"]) == sorted(e["slot_table"])
    with pytest.raises(ValueError, match="slot_table"):
        lg.build_model(w, *(e[c] for c in CAL), slot_table=[1, 2, 3, 4])


def test_a_changed_rule_is_caught(monkeypatch):
    """The comparison is not vacuous: one wrong register value changes a hash."""
    e = next(e for e in BUILT if (e["k"], e["n"]) == (768, 192))
    w = ls.weights(768, 192, e["seed"])
    monkeypatch.setattr(lg, "SCRATCH", lg.SCRATCH + 32)
    d = ls.describe(lg.build_model(w, *(e[c] for c in CAL), slot_table=e["slot_table"]))
    assert d["segs"] != e["segs"] and d["params"] == e["params"]


@pytest.mark.parametrize(
    "k, n, what",
    [
        (576, 64, "577 <= k <= 1120"),
        (1121, 64, "577 <= k <= 1120"),
        (1024, 3072, "do not fit"),
        (1024, 2880, "do not fit"),
    ],
)
def test_out_of_range_is_refused(k, n, what):
    with pytest.raises(ValueError, match=what):
        lg.Plan(k, n)
    assert {(e["k"], e["n"]) for e in NATIVES if e.get("refused")} == {(1024, 3072)}


def test_largest_layers_that_fit():
    lg.Plan(1024, 2848)  # a native build of this shape is in the fixture
    assert any((e["k"], e["n"]) == (1024, 2848) for e in BUILT)
    lg.Plan(640, 4096)


def test_bad_calibration_is_refused():
    w = np.ones((640, 32), np.float32)
    with pytest.raises(ValueError, match="zero points"):
        lg.build_model(w, 0.1, 256, 0.1, 0)
    with pytest.raises(ValueError, match="positive"):
        lg.build_model(w, 0.0, 1, 0.1, 0)


def test_queues_decode_and_follow_the_unit_rules():
    """A generated blob decodes to the generated queues; a register is never
    rewritten with the value the queue last gave it (a8 records aside)."""
    rng = np.random.default_rng(0)
    w = rng.standard_normal((888, 424)).astype(np.float32)
    m = lg.build_model(w, 0.02, 100, 0.3, 120)
    segs = suc.decode_segments(bytes(mre.mcode_initializer(m).raw_data))
    lane_x, lane_y = gs._f32bits(1 / np.float32(0.02)), gs._f32bits(0.3)
    want = lg.queues(888, 424, lane_x, 100, lane_y, 120)
    assert segs == [lg.segment_bytes(q) for q in want]
    for engine, q in enumerate(want):
        state = {}
        assert len(q) % 4 == 0
        for verb, _, reg, val in q:
            if verb == lg.A1 and reg != lg.STROBE[engine]:
                assert state.get(reg) != val
                state[reg] = val


def test_padded_inputs_and_outputs_have_zero_weights():
    rng = np.random.default_rng(1)
    w = rng.uniform(-0.1, 0.1, (700, 40)).astype(np.float32)
    par = np.frombuffer(lg.params(w, 0.01, 128, 0.05, 128), np.uint8)
    p = lg.Plan(700, 40)
    assert par.size == p.C * p.G + 40 and p.K == 704 and p.C == 2
    block = par[2 * p.G - 256 : 2 * p.G].view(np.float32)  # chunk 1: outputs 32..63
    assert np.all(block[:8] != 0) and not block[8:32].any()
    assert np.all(block[32:40] > 0) and not block[40:].any()
