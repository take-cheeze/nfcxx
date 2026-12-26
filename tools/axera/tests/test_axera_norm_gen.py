"""``tools/axera/norm_gen.py`` against native Pulsar2 builds (no Docker, no device).

``data/norm_gen_natives.json.gz`` holds, per native build, the calibration
Pulsar2 chose and hashes of its queues and ``npu_params`` (``norm_sweep.py
fixture``). ``run`` executes generated queues on a small model of the engines:
memory, waits and signals, and the arithmetic of every job, all read from the
registers.
"""

import gzip
import json
import os
import sys
from collections import defaultdict

import numpy as np
import pytest

HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, os.path.join(HERE, ".."))

import graph_stitch as gs
import linear_gen as lg
import norm_gen as ng
import norm_sweep as ns

with gzip.open(os.path.join(HERE, "data", "norm_gen_natives.json.gz")) as f:
    NATIVES = json.load(f)


def test_fixture_covers_the_range():
    equal = {e["name"] for e in NATIVES if e["match"] == "equal"}
    for e in NATIVES:
        op, rows, k, *_, cores = ns.parse_name(e["name"])
        if op == "rms" and rows < 4 and cores == 1 and (rows, k) != (2, 3000):
            assert e["name"] in equal  # the model is Pulsar2's
        if op == "softmax" and rows == cores == 1:
            assert e["name"] in equal
    assert len(NATIVES) == 98 and len(equal) == 35
    ops = {ns.parse_name(e["name"])[0] for e in NATIVES}
    assert ops == {"rms", "add", "mul", "softmax", "split", "silu", "gate"}


@pytest.mark.parametrize("e", NATIVES, ids=lambda e: e["name"])
def test_generated_model_against_the_native_build(e):
    one = e["name"].startswith(("rms", "softmax"))
    kw = {} if one else {"order": tuple(e["order"])}
    if "segments" in e:
        kw["segments"] = e["segments"]
    if e["match"] == "equal":
        kw["slot_table"] = e["slot_table"]
    got = ns.describe(ns.generated(e["name"], e["cal"], **kw))
    assert got["order"] == e["order"]
    if e["match"] == "equal":
        assert got == {t: e[t] for t in got}
    else:
        assert got["segs"] != e["segs"]


def f32(v: int) -> float:
    return float(np.array(v, "<u4").view("<f4"))


class Machine:
    """Engines, memory and IO of one run."""

    def __init__(self, qs, par: bytes, inputs: list, out_bytes, cores: int):
        self.qs, self.par, self.cores = qs, np.frombuffer(par, np.uint8), cores
        self.mem = np.random.default_rng(1).integers(
            0, 256, lg.MEMORY[cores] + lg.SCRATCH_BYTES, dtype=np.uint8
        )  # nothing may depend on what the memory held
        self.io = [np.frombuffer(x.tobytes(), np.uint8) for x in inputs]
        sizes = np.atleast_1d(out_bytes)
        self.io += [np.full(n, 0x7F, np.uint8) for n in sizes]
        self.n_in, self.written = len(inputs), [np.zeros(n, int) for n in sizes]

    def view(self, slot: int, at: int, seen: dict) -> tuple[np.ndarray, int]:
        n = len(self.io)
        if slot == 0:
            return self.mem, at
        if slot == gs.slot_params_blob(n):
            return self.par, at
        # an IO tensor: its offset is a word an earlier PARAM job loaded
        word = (seen["a7"] - 0x80) * 0x20
        return self.io[(slot - 1) // 2], int(self.mem[word : word + 4].view("<u4")[0])

    def read(self, slot, at, size, runs, seen, dtype):
        buf, at = self.view(slot, at, seen)
        rows = [at]
        for stride, more in runs:
            rows = [r + stride * i for i in range(more + 1) for r in rows]
        out = np.stack([buf[r : r + size] for r in rows])
        assert out.shape == (len(rows), size), "read outside the buffer"
        return np.ascontiguousarray(out).view(dtype)

    def main_job(self, r: dict) -> None:
        ctl, core = r[0x160], r[0xDF0]
        size, a, more = r[0x2A0] + 1, r[0x2C0], (r[0x2D0], r[0x310])
        zp = r[0x1A90] if ctl != 0x100F01 else 0
        out_type = "<u2"
        if ctl == 0x100601:
            assert r[0x4E0] == 3
            data = self.read(r[0x4F0], r[0x500], 4, [], r, np.uint8)
        elif ctl == 0x100F01:
            n = (r[0x4E0] + 1) // 2
            word = lambda reg: int(self.read(0, r[reg], 2, [], r, "<u2")[0, 0])
            x = self.read(0, r[0x500], 2 * n, [], r, "<u2").astype(np.int64)
            c = self.read(0, r[0x3E0], r[0x3C0] + 1, [], r, "<u2").astype(np.int64)
            offset = int(np.array(r[0x1EF0], "<u4").view("<i4"))
            assert r[0x9B0] == r[0xB60] == ng.r16(n) - 1
            v = x * word(0x2C0) + c * word(0x620) + offset
            data = np.floor(v / 2**15 + 0.5)
        elif r[0x1BE0] == 0x88:  # a table of 16 segments of 16 intervals
            assert (r[0xC00], r[0xC10], core, ctl) == (0x54, 0x8100, 0, 0x100101)
            assert r[0x1FE0] == r[0x1FF0] == r[0x1D50] == -(-size // 32) - 1
            x = self.read(0, a, size, [more], r, "<u2")
            values = [
                r[0x1050 + 16 * i] >> s & 0xFFFF for i in range(128) for s in (0, 16)
            ]
            starts = [r[0x1960 + 16 * i] >> 16 for i in range(16)]
            scales = [r[0x1860 + 16 * i] for i in range(16)]
            data = ng.simulate_table(x, (values + [r[0x1850]], starts, scales))
        elif core in (0x16D224, 0x16D100):
            assert (ctl, r[0x4E0]) == (0x100501, 2 * (r[0xBF0] + 1) - 1)
            assert (r[0x500], r[0x510], r[0x550]) == (a, *more)
            if core == 0x16D224:  # a job a row; the sum stays in the engine
                n, w = size // 2, r[0xBF0] + 1
                assert (r[0xC10] == 0x400440) == (n % 8 > 0) and w == -(-n // 8) * 8
                if n % 8:
                    assert (r[0xD10], r[0xCF0]) == (4 * n, r[0x310] + 1)
                    assert r[0xD20] == 4 * (ng.r16(n) - n)
                x = self.read(0, a, size, [more], r, "<u2").astype(np.float32)
                table = [r[0x1050 + 16 * i] for i in range(129)]
                assert table[-1] == 0x1FFFF and r[0xE80] == w // 8 - 1
                # the arithmetic is simulate_softmax's; the store keeps the sum aside
                self.soft = (r[0x730], x, f32(r[0xF50]))
                data = np.zeros((len(x), w))
            else:
                at, x, s_x = self.soft
                assert at == a
                cal = {"a": (s_x, 0), "y": (1 / f32(r[0xF50]), 0)}
                y = ng.simulate_softmax(x * np.float32(s_x), cal)
                data = (y / cal["y"][0])[:, : (r[0x710] + 1) // 2]
        elif ctl == 0x100501:
            x = self.read(0, a, size, [more], r, "<u2").astype(float) - zp
            b = self.read(0, r[0x500], r[0x4E0] + 1, [(r[0x510], r[0x550])], r, "<u2")
            b = b.astype(float)
            if core == 0x145100:
                each = (size // 2) // b.shape[1]
                if r[0xA50]:  # one divisor for a whole row
                    assert ng.r16(each) - 1 == r[0xAD0] & 0x3FFFF
                    assert b.shape[1] - 1 == r[0xAD0] >> 18
                else:
                    assert each == 1  # 0xad0 keeps its value, as in native builds
                with np.errstate(divide="ignore", invalid="ignore"):
                    data = x / np.repeat(b, each, 1) * f32(r[0xF50]) + r[0x1B10]
                data = np.nan_to_num(data, nan=r[0x1B10])
            else:
                assert core == 0x144180
                data = x * (b - r[0x1AD0]) / f32(r[0xFD0]) + r[0x1B10]
        elif r[0xC10] in (0x20500, 0x820440):
            k = r[0x310] + 1
            assert (r[0xC10] == 0x820440) == (k > 256 and k % 256 > 0)
            x = self.read(0, a, 32, [more, (r[0x2E0], r[0x320])], r, "<u2").astype(
                float
            )
            lanes = (r[0x710] + 1) // 2
            data = x.reshape(-1, k, 16)[:, :, :lanes].sum(1) * f32(r[0xF50])
            data = data + r[0x1B10]
            assert zp == 0
        elif core == 0x145780:
            x = self.read(0, a, size, [more], r, "<u2").astype(float)
            data = np.sqrt(x * f32(r[0xF50])) / f32(r[0xFD0])
        elif r[0x1A60] == 0xA:
            x = self.read(r[0x2B0], a, size, [more], r, "<f4").astype(float)
            data = x * f32(r[0xF50]) + r[0x1B10]
        else:
            assert (r[0x1A60], core) == (4, 0x145000)
            x = self.read(0, a, size, [more], r, "<u2").astype(float)
            data, out_type = (x - zp) * f32(r[0xF50]), "<f4"
        if data.dtype != np.uint8 and out_type == "<u2":
            data = np.clip(np.rint(data), 0, 65535)
        if data.dtype != np.uint8:
            data = np.ascontiguousarray(data.astype(out_type)).view(np.uint8)
        # a DEQUANT leaves two registers that the next job must not inherit
        dequant = out_type == "<f4"
        assert r[0x7C0] == (0x600 if dequant else 0)
        if core in (0x144180, 0x145100):
            assert r[0x1B50] == 4
        self.store(r[0x720], r[0x730], data, r[0x740], r[0x780], r)
        assert data.shape[1] == r[0x710] + 1

    def store(self, slot, at, data, stride, more, seen) -> None:
        buf, at = self.view(slot, at, seen)
        assert len(data) == more + 1
        for i, row in enumerate(data):
            to = at + i * stride
            assert to + len(row) <= len(buf), "write outside the buffer"
            buf[to : to + len(row)] = row
            if slot:
                self.written[(slot - 1) // 2 - self.n_in][to : to + len(row)] += 1

    def copy_job(self, r: dict, kind: int) -> None:
        if kind == 1 and r[0x4D0] == 0x1000210:
            rows, blocks, stride = r[0x1D0] + 1, r[0x1E0] + 1, r[0x190]
            assert r[0x4E0] == r[0x510] == rows * blocks - 1 and stride == 32 * blocks
            x = self.read(0, r[0x180], stride, [(stride, rows - 1)], r, "<u2")
            y = np.ascontiguousarray(x.T).view(np.uint8).ravel()
            self.mem[r[0x3B0] : r[0x3B0] + y.size] = y
            return
        src, ln, dst = (0x180, 0x160, 0x3B0) if kind == 1 else (0x240, 0x220, 0x350)
        self.mem[r[dst] : r[dst] + r[ln] + 1] = self.par[r[src] : r[src] + r[ln] + 1]

    def run(self, order) -> np.ndarray:
        kinds, signals = lg.KINDS[self.cores], set()
        pos, regs = [0] * len(self.qs), [defaultdict(int) for _ in self.qs]
        while True:
            for e in order:
                start = pos[e]
                while pos[e] < len(self.qs[e]):
                    verb, _, reg, val = self.qs[e][pos[e]]
                    if verb == lg.A2 and val & 0xF == 3:
                        if (val >> 20, val >> 4 & 0xFFFF) not in signals:
                            break
                    elif verb == lg.A2 and val & 0xF == 2:
                        assert val >> 20 == e
                        signals.add((e, val >> 4 & 0xFFFF))
                    elif verb == lg.A7:
                        regs[e]["a7"] = val
                    elif verb in (lg.A1, lg.A8):
                        regs[e][reg] = val
                    pos[e] += 1
                    if verb == lg.A9:
                        if kinds[e] == 2:
                            self.main_job(regs[e])
                        else:
                            self.copy_job(regs[e], kinds[e])
                        break
                if pos[e] != start:
                    break
            else:
                break
        assert all(p == len(q) for p, q in zip(pos, self.qs)), "deadlock"
        once = all((w == 1).all() for w in self.written)
        assert once, "an output byte is not written exactly once"
        outs = [o.view("<f4") for o in self.io[self.n_in :]]
        return outs[0] if len(outs) == 1 else outs


def orders(cores: int, seed: int):
    engines = list(range(len(lg.KINDS[cores])))
    rng = np.random.default_rng(seed)
    return [engines, engines[::-1], [int(e) for e in rng.permutation(engines)]]


@pytest.mark.parametrize("cores", [1, 3])
@pytest.mark.parametrize("scaled", [True, False])
@pytest.mark.parametrize(
    "rows, k",
    [(1, 2), (1, 128), (2, 257), (3, 256), (5, 777), (11, 16), (16, 640), (17, 100)]
    + [(47, 1000), (64, 2560), (130, 512), (300, 20), (33, 10240)],
)
def test_queues_compute_the_norm(rows, k, scaled, cores):
    rng = np.random.default_rng(rows * 7 + k)
    x = (rng.uniform(-1, 0.7, (rows, k)) * rng.uniform(0.3, 2, (rows, 1))).astype(
        np.float32
    )
    g = rng.uniform(-0.5, 1.5, k).astype(np.float32) if scaled else None
    eps = 1e-3
    cal = ng.calibrate(x, g, eps)
    const = ng.rms_params(g, eps, cal)
    qs, words = ng.rms_queues(k, scaled, cal, len(const), rows, cores)
    want = ng.simulate(x, g, eps, cal)
    step, rms = cal["y" if scaled else "unit"][0], np.sqrt((x**2).mean(-1))[:, None]
    # what one step of the input (a tie rounds either way) and of the root move
    slack = 1.5 + 1.1 * cal["a"][0] / rms / step * (1 if g is None else np.abs(g).max())
    slack = slack + np.abs(want) / step * cal["rt"][0] / rms
    for order in orders(cores, k):
        m = Machine(qs, ng.io_words(const, words), [x], 4 * rows * k, cores)
        got = m.run(order).reshape(rows, k)
        assert (np.abs(got - want) / step <= slack).all()


@pytest.mark.parametrize("cores", [1, 3])
@pytest.mark.parametrize(
    "rows, k",
    [(1, 2), (1, 511), (3, 777), (5, 100), (16, 2559), (17, 9), (64, 2559), (300, 20)],
)
def test_queues_compute_the_split_norm(rows, k, cores):
    rng = np.random.default_rng(rows * 7 + k)
    a = (rng.uniform(-1, 0.7, (rows, k)) * rng.uniform(0.5, 2, (rows, 1))).astype("f4")
    c = rng.uniform(-9, 3, (rows, 1)).astype(np.float32)
    g, g_c, eps = rng.uniform(-0.5, 1.5, k).astype(np.float32), 2.85, 1e-3
    cal = ng.calibrate_split(a, c, g, g_c, eps)
    r = np.sqrt(((a.astype(float) ** 2).sum(-1) + c[:, 0] ** 2) / (k + 1) + eps)[
        :, None
    ]
    float_y, float_c = a / r * g, c / r * g_c
    want_c, want = ng.simulate(a, g, eps, cal, c)
    const = ng.rms_params(g, eps, cal, k)
    for slots, order in zip([(0, 1), (1, 0), (0, 1)], orders(cores, k)):
        qs, words = ng.rms_queues(
            k, True, cal, len(const), rows, cores, split=True, slots=slots
        )
        ins = [a, c] if slots == (0, 1) else [c, a]
        out = [4 * rows, 4 * rows * k]
        got_c, got = Machine(qs, ng.io_words(const, words), ins, out, cores).run(order)
        for v, sim, ref, s, s_in, f in (
            (got_c.reshape(c.shape), want_c, float_c, cal["yc"][0], cal["c"][0], g_c),
            (got.reshape(a.shape), want, float_y, cal["y"][0], cal["a"][0], 1.5),
        ):
            # what one step of the input, the root and the variance move
            slack = 1.5 + 1.1 * s_in * f / r / s
            slack = slack + np.abs(ref) / s * (cal["rt"][0] / r + cal["var"][0] / r**2)
            assert (np.abs(v - sim) / s <= slack).all()
            assert (np.abs(v - ref) / s <= 2 * slack).all()


@pytest.mark.parametrize(
    "op, n, cores",
    [("Silu", 512, 1), ("Silu", 9, 3), ("Gate", 777, 1)]
    + [("Silu", 200000, 3), ("Gate", 65537, 1), ("Gate", 200001, 3), ("Mul", 200001, 3)]
    + [("Add", 200000, 3), ("Add", 4097, 3), ("Gate", 655360, 3)],
)
def test_queues_compute_the_gate(op, n, cores):
    rng = np.random.default_rng(n)
    a = rng.uniform(-9, 7, n).astype(np.float32)
    b = rng.uniform(-2, 3, n).astype(np.float32)
    act = ng.silu(a)
    y = {
        "Silu": act,
        "Gate": act * b,
        "Mul": a.astype(float) * b,
        "Add": a.astype(float) + b,
    }[op]
    cal = {"a": a, "b": b, "y": y} | ({"act": act} if op == "Gate" else {})
    cal = {t: ng.minmax16(v) for t, v in cal.items()}
    const = ng.add_words(*(cal[t][0] for t in "aby")) if op == "Add" else b""
    qs, words = ng.flat_queues(op, n, cal, len(const), cores=cores)
    ins = [a] if op == "Silu" else [a, b]
    for order in orders(cores, n):
        got = Machine(qs, ng.io_words(const, words), ins, 4 * n, cores).run(order)
        # one step of a or of the table's interpolation, times b
        assert np.abs(got - y).max() / cal["y"][0] < 6


@pytest.mark.parametrize(
    "lo, hi", [(-0.2, 0.1), (-1, 0.8), (-10, 8), (-60, 55), (-9, -2)]
)
def test_silu_table_is_close_on_every_code(lo, hi):
    a = ng.minmax16(np.array([lo, hi]))
    x = (np.arange(65536) - a[1]) * a[0]
    y = ng.minmax16(ng.silu(x))
    exact = np.clip(ng.silu(x) / y[0] + y[1], 0, 65535)
    tab = ng.silu_table({"a": a, "act": y})
    values, starts, scales = tab
    assert len(values) == 257 and starts[0] == 0 and starts == sorted(starts)
    assert all(16 <= q <= 65535 for q in scales)
    # no segment is read past its 16th interval
    used = [(b, q) for b, q in zip(starts, scales) if b < 65535]
    for (b, q), end in zip(used, [b for b, _ in used[1:]] + [65536]):
        assert (end - 1 - b) * q <= 16 << 16
    assert np.abs(ng.simulate_table(np.arange(65536), tab) - exact).max() < 6


@pytest.mark.parametrize("op", ["Add", "Mul"])
@pytest.mark.parametrize("n", [1, 9, 512, 777, 65536, 65537, 200000])
def test_queues_compute_add_and_mul(op, n):
    rng = np.random.default_rng(n)
    a, b = (
        rng.uniform(-1, 0.5, n).astype(np.float32),
        rng.uniform(-2, 3, n).astype(np.float32),
    )
    y = a.astype(float) * b if op == "Mul" else a.astype(float) + b
    cal = {t: ng.minmax16(v) for t, v in {"a": a, "b": b, "y": y}.items()}
    const = ng.add_words(*(cal[t][0] for t in "aby")) if op == "Add" else b""
    qs, words = ng.flat_queues(op, n, cal, len(const))
    for order in orders(1, n):
        got = Machine(qs, ng.io_words(const, words), [a, b], 4 * n, 1).run(order)
        assert np.abs(got - y).max() / cal["y"][0] < 3.5


@pytest.mark.parametrize("cores", [1, 3])
@pytest.mark.parametrize(
    "rows, k",
    [
        (1, 2),
        (1, 512),
        (2, 8),
        (3, 777),
        (7, 300),
        (64, 2048),
        (5, 10240),
        (128, 10240),
    ],
)
def test_queues_compute_the_softmax(rows, k, cores):
    rng = np.random.default_rng(rows + k)
    a = ng.minmax16(rng.uniform(-6, 6, (rows, k)))
    # on the grid of the input codes: which way a tie rounds is not the queues' doing
    x = ((rng.integers(0, 65536, (rows, k)) - a[1]) * a[0]).astype(np.float32)
    y = np.exp(x.astype(float) - x.max(-1, keepdims=True))
    y /= y.sum(-1, keepdims=True)
    cal = {"a": a, "y": ng.minmax16(y)}
    want = ng.simulate_softmax(x, cal)
    assert np.abs(want - y).max() < 2e-3 * y.max()
    qs, words = ng.softmax_queues(k, cal, rows, cores)
    for order in orders(cores, k):
        m = Machine(qs, ng.io_words(b"", words), [x], 4 * x.size, cores)
        got = m.run(order).reshape(x.shape)
        assert np.abs(got - want).max() / cal["y"][0] < 1.5


def test_a_missing_wait_is_caught(monkeypatch):
    """Without the wait for the transposed copy some engine order reads too early."""
    x = np.random.default_rng(0).uniform(-1, 1, (32, 512)).astype(np.float32)
    cal = ng.calibrate(x, None, 1e-3)
    const = ng.rms_params(None, 1e-3, cal)
    qs, words = ng.rms_queues(512, False, cal, len(const), 32)
    want = ng.simulate(x, None, 1e-3, cal)
    qs[2] = [r for r in qs[2] if r != (lg.A2, 0, 0, lg.wait(3, 2))]
    wrong = 0
    for order in ([2, 0, 1, 3, 4], [3, 4, 2, 0, 1]):
        got = Machine(qs, ng.io_words(const, words), [x], 4 * x.size, 1).run(order)
        wrong += np.abs(got.reshape(x.shape) - want).max() / cal["unit"][0] > 100
    assert wrong


@pytest.mark.parametrize("k", [2, 128, 2560, 10240])
@pytest.mark.parametrize("rows", [1, 3, 4, 12, 15, 16, 40, 1536])
@pytest.mark.parametrize("cores", [1, 3])
def test_blocks_cover_the_rows_once(k, rows, cores):
    blocks = [b for core in ng.tiles(k, rows, cores) for b in core]
    seen = [r for at, n in sorted(blocks) for r in range(at, at + n)]
    assert seen == list(range(rows)) and all(n > 0 for _, n in blocks)


def test_the_unit_rules_hold():
    """No register is written twice with one value; an ``a8`` slot always is."""
    cal = ng.calibrate(np.random.default_rng(0).normal(size=(40, 300)), None, 1e-3)
    for q in ng.rms_queues(300, False, cal, 6, 40)[0]:
        state = {}
        for verb, _, reg, val in q:
            if verb == lg.A1 and reg not in lg.STROBE.values():
                assert state.get(reg) != val, hex(reg)
            if verb in (lg.A1, lg.A8):
                state[reg] = val


def test_split_norm_refuses_what_it_cannot_express():
    rng = np.random.default_rng(0)
    a, c, g = rng.normal(size=(2, 8)), rng.normal(size=(2, 1)), np.ones(8)
    cal = ng.calibrate_split(a, c, g, 2.0, 1e-3)
    ng.split_model(8, g, 2.0, 1e-3, cal, 2)
    with pytest.raises(ValueError, match="positive"):
        ng.split_model(8, g, -2.0, 1e-3, cal, 2)
    # the factor of c is only in yc's scale, so the two must agree
    with pytest.raises(ValueError, match="yc's scale"):
        ng.split_model(8, g, 3.0, 1e-3, cal, 2)
    with pytest.raises(ValueError, match="cores"):
        ng.flat_model("Silu", [1, 8], {}, cores=2)


def test_out_of_range_is_refused():
    x = np.ones((2, 8), np.float32)
    cal = ng.calibrate(x, None, 1e-3)
    for k, rows, cores in ((1, 1, 1), (10241, 1, 1), (8, 0, 1), (8, 1, 2)):
        with pytest.raises(ValueError):
            ng.rms_queues(k, False, cal, 6, rows, cores)
    with pytest.raises(ValueError, match="zero point"):
        ng.rms_queues(8, False, cal | {"rt": (1e-3, 5)}, 6)
    soft = {"a": (1e-3, 9), "y": (1e-5, 0)}
    for k, rows, cores in ((1, 1, 1), (10241, 1, 1), (8, 0, 1), (8, 1, 2)):
        with pytest.raises(ValueError):
            ng.softmax_queues(k, soft, rows, cores)
    with pytest.raises(ValueError, match="zero point"):
        ng.softmax_queues(8, soft | {"y": (1e-5, 3)})
    with pytest.raises(ValueError, match="expected g"):
        ng.rms_model(8, np.ones(7), 1e-3, cal)
    with pytest.raises(ValueError, match="unknown op"):
        ng.flat_model("Div", [1, 8], cal)
    with pytest.raises(ValueError, match="output scale"):
        ng.add_words(1.0, 0.1, 0.4)
