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
import linear_emit as le
import linear_gen as lg
import linear_sweep as ls
import misc_op_record_emit as mre
import short_unit_codec as suc

with gzip.open(os.path.join(HERE, "data", "linear_gen_natives.json.gz")) as f:
    NATIVES = json.load(f)
EQUAL = [e for e in NATIVES if e["match"] == "equal"]
CAL = ("s_x", "zp_x", "s_y", "zp_y")
SHAPE = ("rows", "cores", "bits")


def _id(e):
    return f"b{e['bits']}c{e['cores']}r{e['rows']}k{e['k']}n{e['n']}s{e['seed']}"


def test_fixture_covers_the_range():
    for bits, low in ((8, 577), (16, 64)):
        ks = [e["k"] for e in NATIVES if e["bits"] == bits]
        assert min(ks) == low and max(ks) == 10240
    # one segment and weights that fit: the model is Pulsar2's
    for e in NATIVES:
        p = lg.Plan(e["k"], e["n"], e["rows"], e["cores"], e["bits"])
        if e["bits"] == 16:  # below 320 inputs Pulsar2 uses another layout
            if e["cores"] == 1 and p.S == 1 and not p.ring and p.k >= 320:
                small = e["rows"] * max(p.k, p.n) <= lg.IO_JOB // 2
                assert e["match"] == ("equal" if small else "own"), _id(e)
            continue
        if e["cores"] == 1 and p.S == 1 and not p.ring and e["rows"] <= 64:
            assert e["match"] == "equal", _id(e)
    assert {e["match"] for e in NATIVES} == {"equal", "no_delay", "own"}
    assert {2, 3, 4, 5, 7, 8, 12, 16, 24, 32, 64, 96, 128} <= {
        e["rows"] for e in NATIVES
    }
    # Pulsar2 orders the conversion jobs differently here, or uses more of them
    other = {
        (e["rows"], e["k"], e["n"])
        for e in NATIVES
        if not e["same_data"] and e["cores"] == 1 and e["bits"] == 8
    }
    assert other == {
        *((96, 768, 96), (128, 1024, 2560), (128, 2560, 640)),
        *((64, 2560, 10240), (64, 10240, 2560), (128, 10240, 2560)),
    }


@pytest.mark.parametrize("e", NATIVES, ids=_id)
def test_generated_model_against_the_native_build(e):
    if e["k"] * e["n"] > 8_000_000:
        # the weight table alone takes seconds: queues and layout only
        q = lg.queues(
            e["k"], e["n"], 1, e["zp_x"], 1, e["zp_y"], **{f: e[f] for f in SHAPE}
        )
        assert all(len(r) % 4 == 0 for r in q)
        return
    w = ls.weights(e["k"], e["n"], e["seed"])
    table = e["slot_table"] if e["match"] != "own" else None
    cal = [e[c] for c in CAL]
    shape = {f: e[f] for f in SHAPE}
    d = ls.describe(lg.build_model(w, *cal, slot_table=table, **shape))
    if e["same_data"]:
        for field in ("params", "rest", "blob"):
            assert d[field] == e[field], field
    if e["match"] == "equal":
        assert d["segs"] == e["segs"]
    if e["match"] == "no_delay":
        assert d["no_delay"] == e["no_delay"]
    if e["file_equal"]:
        assert d["file"] == e["file"]


def _run(k, n, order, rows=1, cores=1, bits=8):
    """Run the queues' waits, signals and launches with one engine order.
    A weight load must find the weights of its own chunk in the region, every
    output chunk must be written once from all of its segments, and no
    conversion of y may start before all chunks are computed."""
    p = lg.Plan(k, n, rows, cores, bits)
    kinds = lg.KINDS[cores]
    qs = lg.queues(k, n, 1, 128, 1, 128, rows=rows, cores=cores, bits=bits)
    pos, regs = [0] * len(qs), [{} for _ in qs]
    signals, region, done, jobs = set(), {}, {}, {m: 0 for m in p.work}
    staged, x_done, y_done = {m: [] for m in p.work}, 0, 0
    computed = set()
    while True:
        for e in order:
            moved, kind = False, kinds[e]
            while pos[e] < len(qs[e]):
                verb, _, reg, val = qs[e][pos[e]]
                if verb == lg.A2 and val & 0xF == 3:
                    if (val >> 20, val >> 4 & 0xFFFF) not in signals:
                        break
                elif verb == lg.A2 and val & 0xF == 2:
                    assert val >> 20 == e
                    signals.add((e, val >> 4 & 0xFFFF))
                elif verb in (lg.A1, lg.A8):
                    regs[e][reg] = val
                elif verb == lg.A9 and kind in (1, 4):
                    at = (0x240, 0x220, 0x350) if kind == 4 else (0x180, 0x160, 0x3B0)
                    src, ln, dst = (regs[e][r] for r in at)
                    assert dst + ln < p.base
                    region[dst] = (src, ln + 1)
                elif verb == lg.A9 and kind == 2:
                    if regs[e][0x160] == 0x100101:
                        if regs[e][0x290] == 0x1003FD00:
                            x_done += 1
                        else:
                            assert len(computed) == p.C * p.S, "y read too early"
                            y_done += 1
                elif verb == lg.A9:
                    code = regs[e][lg.STROBE[0]]
                    if code & 0x1000000:  # the compute staged before
                        assert x_done == len(p.x_jobs), "x read too early"
                        computed.update(staged[e])
                        staged[e] = []
                    if code & 0x2000000 and regs[e][0x370] != 0x40018:
                        i, sg = divmod(jobs[e], p.S)
                        chunk = p.work[e][i]
                        want = p.part(chunk, sg)
                        assert region[regs[e][0x260]] == want, (chunk, sg)
                        jobs[e] += 1
                        staged[e].append((chunk, sg))
                        done.setdefault(chunk, []).append(sg)
                pos[e] += 1
                moved = True
                if verb == lg.A9:
                    break  # one launch, then the engines are ranked again
            if moved:
                break
        else:
            break
    assert all(pos[e] == len(q) for e, q in enumerate(qs)), "deadlock"
    assert done == {c: list(range(p.S)) for c in range(p.C)}
    assert y_done == len(p.y_jobs)


@pytest.mark.parametrize(
    "k, n",
    [(768, 96), (640, 32), (1280, 768), (1024, 3072), (1024, 8193), (3072, 2048)]
    + [(2560, 2049), (2560, 10240), (10240, 2560), (8192, 100)],
)
@pytest.mark.parametrize("rows, cores", [(1, 1), (64, 1), (1, 3), (64, 3)])
@pytest.mark.parametrize("bits", [8, 16])
def test_no_weights_are_overwritten_and_no_engine_hangs(k, n, rows, cores, bits):
    engines = list(range(len(lg.KINDS[cores])))
    rng = np.random.default_rng(k + n)
    for order in [
        engines,
        engines[::-1],
        *(rng.permutation(engines) for _ in range(2)),
    ]:
        _run(k, n, [int(e) for e in order], rows, cores, bits)


@pytest.mark.parametrize("width", [64, 100, 768, 1000, 2560, 10240, 60000])
@pytest.mark.parametrize("rows", [1, 3, 32, 97, 128])
@pytest.mark.parametrize("cores", [1, 3])
@pytest.mark.parametrize("bits", [8, 16])
def test_conversion_jobs_cover_the_tensor_once(width, rows, cores, bits):
    """Every element is converted by one job, no run is over the limit."""
    jobs = lg.io_jobs(width, rows, cores, bits)
    seen = np.zeros(width * rows, np.int8)
    for first, run, count in jobs:
        assert run <= lg.IO_JOB
        assert count == 1 or run == width
        seen[first : first + run * count] += 1
    assert (seen == 1).all() and len(jobs) <= 4


@pytest.mark.parametrize("k, cores", [(900, 1), (900, 3), (2560, 1), (2560, 3)])
@pytest.mark.parametrize("n", [100, 128])
def test_mode_bit_of_an_output_that_is_no_multiple_of_64_bytes(k, n, cores):
    """With 8 bits set for odd rows, clear for even ones, padded outputs or not. With
    the bit wrong the card stops the run (2 x 900 x 330 and 5 x 2560 x 100)."""
    for rows in (1, 2, 3, 4, 5, 32, 33, 128):
        qs = lg.queues(k, n, 1, 128, 1, 128, rows=rows, cores=cores)
        modes = {
            val
            for q, kind in zip(qs, lg.KINDS[cores], strict=True)
            for verb, _, reg, val in (q if kind == 0 else [])
            if verb == lg.A1 and reg == 0x390 and val & 0x8000
        }
        assert modes and all(bool(v & 0x40000) == bool(rows % 2) for v in modes)


def test_a_missing_reuse_wait_is_caught(monkeypatch):
    """Without the waits that guard a reused slot the simulation fails."""
    orig = lg.copy_queue

    def no_waits(e, p):
        return [r for r in orig(e, p) if not (r[0] == lg.A2 and r[3] & 0xF == 3)]

    monkeypatch.setattr(lg, "copy_queue", no_waits)
    with pytest.raises((AssertionError, KeyError)):
        _run(1024, 3072, (3, 4, 0, 1, 2))


@pytest.mark.parametrize("rows", [1, 3, 9, 32, 128])
@pytest.mark.parametrize(
    "k, n",
    [(1024, 3072), (2560, 10240), (1280, 2048), (10240, 2560), (1150, 33), (777, 96)],
)
@pytest.mark.parametrize("cores", [1, 3])
@pytest.mark.parametrize("bits", [8, 16])
def test_buffers_do_not_overlap(k, n, rows, cores, bits):
    if (bits, cores, rows) == (16, 1, 128) and k * n == 2560 * 10240:
        # x and y alone are 3.3 MB, one core has 3.1
        with pytest.raises(ValueError, match="fit the weight region"):
            lg.Plan(k, n, rows, cores, bits)
        return
    p = lg.Plan(k, n, rows, cores, bits)
    spans = {(v, v + p.part(*key)[1]) for key, v in p.dst.items()}
    spans |= {(v, v + 128 * rows) for v in p.acc.values()}
    spans |= {(p.x, p.x + p.B * p.K * rows), (p.y, p.y + p.B * p.N * rows)}
    spans |= {(p.param_x, p.param_x + 32), (p.param_y, p.param_y + 32)}
    spans = sorted(spans)
    assert spans[-1][1] <= p.end
    assert all(a[1] <= b[0] for a, b in pairwise(spans)), (k, n)
    crossing = [s for s in spans if s[0] < p.base < s[1]]
    assert not crossing


def test_slot_table_order_is_the_only_free_choice():
    e = next(
        e for e in EQUAL if (e["k"], e["n"], e["rows"], e["bits"]) == (768, 192, 1, 8)
    )
    w = ls.weights(768, 192, e["seed"])
    plain = ls.describe(lg.build_model(w, *(e[c] for c in CAL)))
    assert plain["segs"][1:] == e["segs"][1:]
    assert sorted(plain["slot_table"]) == sorted(e["slot_table"])
    with pytest.raises(ValueError, match="slot_table"):
        lg.build_model(w, *(e[c] for c in CAL), slot_table=[1, 2, 3, 4])


def test_a_changed_rule_is_caught(monkeypatch):
    """The comparison is not vacuous: one wrong register value changes a hash."""
    e = next(
        e for e in EQUAL if (e["k"], e["n"], e["rows"], e["bits"]) == (768, 192, 1, 8)
    )
    w = ls.weights(768, 192, e["seed"])
    monkeypatch.setitem(lg.MEMORY, 1, lg.MEMORY[1] + 32)
    d = ls.describe(lg.build_model(w, *(e[c] for c in CAL), slot_table=e["slot_table"]))
    assert d["segs"] != e["segs"] and d["params"] == e["params"]


@pytest.mark.parametrize("k, n", [(576, 64), (16385, 64), (1024, 0)])
def test_out_of_range_is_refused(k, n):
    with pytest.raises(ValueError, match="linear layer"):
        lg.Plan(k, n)


@pytest.mark.parametrize("cores", [0, 2])
def test_core_count_out_of_range_is_refused(cores):
    with pytest.raises(ValueError, match="cores"):
        lg.Plan(1024, 64, 1, cores)


@pytest.mark.parametrize("rows", [0, 129])
def test_row_count_out_of_range_is_refused(rows):
    with pytest.raises(ValueError, match="rows"):
        lg.Plan(1024, 64, rows)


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


@pytest.mark.parametrize("rows", [1, 2, 3, 64])
@pytest.mark.parametrize("n", [1, 16, 17, 32, 100, 112, 330])
@pytest.mark.parametrize("k", [100, 900])
def test_short_last_chunk_with_16_bits(k, n, rows):
    """A last chunk that needs 16 outputs or fewer has 16 (a full one stops the
    card: 1 x 777 x 100). Its mode bit is set for odd rows: 32 bytes a row."""
    p = lg.Plan(k, n, rows, bits=16)
    short = 0 < n % 32 <= 16
    assert p.outs(p.C - 1) == (16 if short else 32)
    assert all(p.outs(c) == 32 for c in range(p.C - 1))
    par = lg.params(ls.weights(k, n, 1), 0.01, 5, 0.02, 7, rows, bits=16)
    assert len(par) == sum(p.part(p.C - 1, p.S - 1)) + 20 * (
        len(p.x_jobs) + len(p.y_jobs)
    )
    modes = [
        val
        for e in (0, 1)
        for verb, _, reg, val in lg.matrix_queue(e, p, 5)
        if verb == lg.A1 and reg == 0x390
    ]
    assert any(v & 0x40000 for v in modes) == (short and rows % 2 == 1)


def test_16_bit_input_segments():
    """No segment holds more than 288 input pairs: a larger first one (1696, 3376,
    5696) stops the card. 1696, 3376 and 6144 are native builds."""
    assert le.u16_segments(1696) == [32, 272, 272, 272]
    assert le.u16_segments(576) == [288] and le.u16_segments(592) == [24, 272]
    for k in range(16, 16385, 16):
        segs = le.u16_segments(k)
        assert sum(segs) == k // 2 and 0 < min(segs) and max(segs) <= 288


@pytest.mark.parametrize("bits", [4, 12])
def test_other_widths_are_refused(bits):
    with pytest.raises(ValueError, match="bits"):
        lg.Plan(1024, 64, bits=bits)
