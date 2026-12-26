"""``tools/axera/linear_gen.py`` against native Pulsar2 builds (no Docker, no device).

``data/linear_gen_natives.json.gz`` holds, per native build of ``MatMul(x
[1, k], w [k, n])``, the calibration Pulsar2 chose and SHA-256 of each
decompressed queue (with and without delays), of ``npu_params``, of the blob's
fields and of the model without the blob (``linear_sweep.py fixture``). The
weights are regenerated from the build's seed.
"""

import gzip
import json
import os
import sys
from itertools import pairwise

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
EQUAL = [e for e in NATIVES if e["match"] == "equal"]
CAL = ("s_x", "zp_x", "s_y", "zp_y")


def _id(e):
    return f"k{e['k']}n{e['n']}s{e['seed']}"


def test_fixture_covers_the_range():
    assert min(e["k"] for e in NATIVES) == 577 and max(e["k"] for e in NATIVES) == 10240
    # one segment and weights that fit: the model is Pulsar2's
    for e in NATIVES:
        p = lg.Plan(e["k"], e["n"])
        if p.S == 1 and not p.ring:
            assert e["match"] == "equal", _id(e)
    assert {e["match"] for e in NATIVES} == {"equal", "no_delay", "own"}
    one = [e for e in EQUAL if e["k"] <= 1152]
    assert any(e["k"] % 32 for e in one) and any(e["n"] % 32 for e in one)
    assert any(-(-e["n"] // 32) % 2 for e in one) and any(e["n"] <= 32 for e in one)


@pytest.mark.parametrize("e", NATIVES, ids=_id)
def test_generated_model_against_the_native_build(e):
    if e["k"] * e["n"] > 8_000_000:
        # the weight table alone takes seconds: queues and layout only
        q = lg.queues(e["k"], e["n"], 1, e["zp_x"], 1, e["zp_y"])
        assert all(len(r) % 4 == 0 for r in q)
        return
    w = ls.weights(e["k"], e["n"], e["seed"])
    table = e["slot_table"] if e["match"] != "own" else None
    d = ls.describe(lg.build_model(w, *(e[c] for c in CAL), slot_table=table))
    for field in ("params", "rest", "blob"):
        assert d[field] == e[field], field
    if e["match"] == "equal":
        assert d["segs"] == e["segs"]
    if e["match"] == "no_delay":
        assert d["no_delay"] == e["no_delay"]
    if e["file_equal"]:
        assert d["file"] == e["file"]


def _run(k, n, priority):
    """Run the queues' waits, signals and launches with one engine order.
    A weight load must find the weights of its own chunk in the region, every
    output chunk must be written once from all of its segments."""
    p = lg.Plan(k, n)
    qs = lg.queues(k, n, 1, 128, 1, 128)
    pos, regs = [0] * 5, [{} for _ in range(5)]
    signals, region, done = set(), {}, {}
    jobs = {0: [], 1: []}  # weight loads of each matrix engine: (chunk, segment)
    while True:
        for e in priority:
            moved = False
            while pos[e] < len(qs[e]):
                verb, _, reg, val = qs[e][pos[e]]
                if verb == lg.A2 and val & 0xF == 3:
                    if (val >> 20, val >> 4 & 0xFFFF) not in signals:
                        break
                elif verb == lg.A2 and val & 0xF == 2:
                    signals.add((val >> 20, val >> 4 & 0xFFFF))
                elif verb in (lg.A1, lg.A8):
                    regs[e][reg] = val
                elif verb == lg.A9 and e >= 3:
                    src, ln, dst = ((0x240, 0x220, 0x350), (0x180, 0x160, 0x3B0))[
                        e == 3
                    ]
                    src, ln, dst = (regs[e][r] for r in (src, ln, dst))
                    assert dst + ln < lg.SCRATCH
                    region[dst] = (src, ln + 1)
                elif verb == lg.A9 and e <= 1:
                    code = regs[e][lg.STROBE[e]]
                    if code & 0x2000000 and regs[e][0x240] != 0xFF:
                        i, sg = divmod(len(jobs[e]), p.S)
                        c = 4 if e == 1 else 3
                        chunk = p.chunk(c, i)
                        want = (chunk * p.G + p.seg_off[sg], p.seg_len[sg])
                        assert region[regs[e][0x260]] == want, (chunk, sg)
                        jobs[e].append((chunk, sg))
                        done.setdefault(chunk, []).append(sg)
                pos[e] += 1
                moved = True
                if verb == lg.A9:
                    break  # one launch, then the engines are ranked again
            if moved:
                break
        else:
            break
    assert all(pos[e] == len(qs[e]) for e in range(5)), "deadlock"
    assert done == {c: list(range(p.S)) for c in range(p.C)}


@pytest.mark.parametrize(
    "k, n",
    [(768, 96), (640, 32), (1280, 768), (1024, 3072), (1024, 8193), (3072, 2048)]
    + [(2560, 2049), (2560, 10240), (10240, 2560), (8192, 100)],
)
@pytest.mark.parametrize(
    "priority", [(3, 4, 0, 1, 2), (4, 3, 1, 0, 2), (2, 0, 1, 3, 4), (4, 1, 2, 3, 0)]
)
def test_no_weights_are_overwritten_and_no_engine_hangs(k, n, priority):
    _run(k, n, priority)


def test_a_missing_reuse_wait_is_caught(monkeypatch):
    """Without the waits that guard a reused slot the simulation fails."""
    orig = lg.copy_queue

    def no_waits(e, p):
        return [r for r in orig(e, p) if not (r[0] == lg.A2 and r[3] & 0xF == 3)]

    monkeypatch.setattr(lg, "copy_queue", no_waits)
    with pytest.raises(AssertionError):
        _run(1024, 3072, (3, 4, 0, 1, 2))


def test_buffers_do_not_overlap():
    for k, n in [(1024, 3072), (2560, 10240), (1280, 2048), (10240, 2560), (1150, 33)]:
        p = lg.Plan(k, n)
        spans = {(v, v + p.seg_len[key[2]]) for key, v in p.dst.items()}
        spans |= {(v, v + 128) for v in p.acc.values()}
        spans |= {(p.x, p.x + lg.r32(k)), (p.y, p.y + lg.r32(n))}
        spans |= {(p.param_x, p.param_x + 32), (p.param_y, p.param_y + 32)}
        spans = sorted(spans)
        assert spans[-1][1] <= lg.SCRATCH_END
        assert all(a[1] <= b[0] for a, b in pairwise(spans)), (k, n)


def test_slot_table_order_is_the_only_free_choice():
    e = next(e for e in EQUAL if (e["k"], e["n"]) == (768, 192))
    w = ls.weights(768, 192, e["seed"])
    plain = ls.describe(lg.build_model(w, *(e[c] for c in CAL)))
    assert plain["segs"][1:] == e["segs"][1:]
    assert sorted(plain["slot_table"]) == sorted(e["slot_table"])
    with pytest.raises(ValueError, match="slot_table"):
        lg.build_model(w, *(e[c] for c in CAL), slot_table=[1, 2, 3, 4])


def test_a_changed_rule_is_caught(monkeypatch):
    """The comparison is not vacuous: one wrong register value changes a hash."""
    e = next(e for e in EQUAL if (e["k"], e["n"]) == (768, 192))
    w = ls.weights(768, 192, e["seed"])
    monkeypatch.setattr(lg, "SCRATCH", lg.SCRATCH + 32)
    d = ls.describe(lg.build_model(w, *(e[c] for c in CAL), slot_table=e["slot_table"]))
    assert d["segs"] != e["segs"] and d["params"] == e["params"]


@pytest.mark.parametrize("k, n", [(576, 64), (16385, 64), (1024, 0)])
def test_out_of_range_is_refused(k, n):
    with pytest.raises(ValueError, match="linear layer"):
        lg.Plan(k, n)


def test_when_the_region_is_reused():
    assert lg.Plan(1024, 2848).ring == 0  # native build in the fixture
    assert lg.Plan(1024, 3072).ring > 2
    assert [lg.Plan(k, 64).S for k in (1120, 1152, 1153, 2240, 2272)] == [1, 1, 2, 2, 3]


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
