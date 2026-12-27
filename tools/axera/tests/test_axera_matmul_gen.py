"""``tools/axera/matmul_gen.py`` on a model of the engines (no Docker, no device).

``Machine`` executes generated queues: every address, loop and constant is read
from the registers. It also keeps, per byte of memory, which job wrote it and which
jobs read it, and requires a chain of signals and waits between any two accesses of
different engines that conflict. ``data/matmul_gen_natives.json.gz`` holds the
registers of the matrix engines' jobs in native Pulsar2 builds.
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
import matmul_gen as mg
import norm_gen as ng
import norm_sweep as ns

with gzip.open(os.path.join(HERE, "data", "matmul_gen_natives.json.gz")) as f:
    NATIVES = json.load(f)


def f32(v: int) -> float:
    return float(np.array(v, "<u4").view("<f4"))


class Race(AssertionError):
    pass


class Machine:
    def __init__(self, qs, par: bytes, inputs, out_shape, cores=1):
        """``inputs``: the input tensors in IO order."""
        size = lg.MEMORY[cores] + lg.SCRATCH_BYTES
        self.kinds, count = lg.KINDS[cores], len(qs)
        self.qs, self.par = qs, np.frombuffer(par, np.uint8)
        self.mem = np.random.default_rng(1).integers(0, 256, size, dtype=np.uint8)
        self.io = [np.frombuffer(x.tobytes(), np.uint8) for x in inputs]
        self.io.append(np.zeros(4 * int(np.prod(out_shape)), np.uint8))
        self.written, self.out = np.zeros(self.io[-1].size, int), len(inputs)
        self.shape = out_shape
        self.wrote = np.full((2, size), -1, np.int32)  # engine, job
        self.reads = np.full((count, size), -1, np.int32)  # last job of each engine
        self.clock = [
            np.full(count, -1) for _ in range(count)
        ]  # last finished job known
        self.jobs = [0] * count

    # -- memory with race checks -------------------------------------------------

    def _index(self, at, size, loops):
        rows = np.array([at])
        for stride, more in loops:
            rows = (rows[None] + stride * np.arange(more + 1)[:, None]).ravel()
        return rows[:, None] + np.arange(size)

    def _after_writer(self, e, i):
        who, job = self.wrote[0][i], self.wrote[1][i]
        ok = (who < 0) | (who == e) | (job <= self.clock[e][who])
        if not ok.all():
            raise Race(f"engine {e} does not wait for the writer of {i[~ok][:3]}")

    def load(self, e, at, size, loops, dtype):
        i = self._index(at, size, loops)
        self._after_writer(e, i)
        self.reads[e][i] = self.jobs[e]
        return self.mem[i].view(dtype)

    def save(self, e, at, loops, data):
        data = np.ascontiguousarray(data).view(np.uint8)
        i = self._index(at, data.shape[1], loops)
        assert i.shape == data.shape and i.max() < self.mem.size
        self._after_writer(e, i)
        for other in range(len(self.qs)):
            late = self.reads[other][i] > self.clock[e][other]
            if other != e and late.any():
                raise Race(f"engine {e} overwrites what engine {other} still reads")
        self.mem[i], self.wrote[0][i], self.wrote[1][i] = data, e, self.jobs[e]

    def io_at(self, e, slot, r):
        word = (r["a7"] - 0x80) * 0x20
        at = int(self.load(e, word, 4, [], "<u4")[0, 0])
        return self.io[(slot - 1) // 2], at

    # -- jobs --------------------------------------------------------------------

    def main(self, e, r):
        loops = [(r[0x2D0], r[0x310])]
        # 0x600 turns the output to float32; left over from a DEQUANT it makes a
        # job write past its buffer
        assert r[0x7C0] == (0x600 if r[0x720] else 0)
        assert r[0x2E0] == r[0x320] == 0 and r[0x750] == r[0x790] == 0
        size, out = r[0x2A0] + 1, [(r[0x740], r[0x780])]
        if r[0x160] == 0x100601:  # PARAM: four bytes of npu_params
            assert (r[0x4F0], r[0x4E0]) == (gs.slot_params_blob(len(self.io)), 3)
            return self.save(e, r[0x730], out, self.par[r[0x500] : r[0x500] + 4][None])
        if r[0x160] == 0x100501:  # low = x - 256 * high
            x = self.load(e, r[0x2C0], size, loops, "<i2").astype(int)
            h = self.load(e, r[0x500], r[0x4E0] + 1, [], "i1").astype(int)
            assert r[0x510] == r[0x550] == 0 and f32(r[0xF50]) == 256
            y = x - 256 * h
            assert y.min() >= 0 and y.max() <= 255
            return self.save(e, r[0x730], out, y.astype("u1"))
        if r[0xC10] == 0x20:  # the high byte
            x = self.load(e, r[0x2C0], size, loops, "<i2")
            return self.save(e, r[0x730], out, (x >> 8).astype("i1"))
        scale, slot_in, slot_out = f32(r[0xF50]), r[0x2B0], r[0x720]
        if r[0x1A60] == 0xA:  # QUANT to signed codes
            assert (r[0x1B50], r[0x1B10]) == (5, 0)
            buf, at = self.io_at(e, slot_in, r)
            i = self._index(at, size, loops)
            q = np.clip(np.rint(buf[i].view("<f4") * scale), -32768, 32767)
            return self.save(e, r[0x730], out, q.astype("<i2"))
        assert (r[0x1A60], r[0x1B50]) == (4, 0xA)
        x = self.load(e, r[0x2C0], size, loops, "<u2").astype(float)
        buf, at = self.io_at(e, slot_out, r)
        i = self._index(at, r[0x710] + 1, out)
        y = np.ascontiguousarray(((x - r[0x1A90]) * scale).astype("<f4"))
        buf[i] = y.view(np.uint8)
        self.written[i] += 1

    def copy3(self, e, r):
        if r[0x4D0] != 0x1000210:
            size = r[0x160] + 1
            return self.save(e, r[0x3B0], [], self.par[r[0x180] :][:size][None])
        rows, blocks = r[0x1D0] + 1, r[0x1E0] + 1
        assert (r[0x160], r[0x1A0], r[0x4E0]) == (31, 32, rows * blocks - 1)
        loops = [(r[0x190], rows - 1), (r[0x1A0], blocks - 1)]
        x = self.load(e, r[0x180], 32, loops, "<u2")  # blocks * rows runs of 16
        # 16 x 16 pieces, turned, in the order they leave the engine
        y = x.reshape(-1, 16, 16).transpose(0, 2, 1).reshape(-1, 16)
        if r[0x390] == 511:
            y, loops = y.reshape(-1, 256), [(r[0x3C0], r[0x400])]
        else:
            loops = [(r[0x3C0], r[0x400]), (r[0x3D0], r[0x410]), (r[0x3E0], r[0x420])]
        assert y.nbytes // len(y) == r[0x390] + 1
        self.save(e, r[0x3B0], loops, y)

    def copy4(self, e, r):
        self.save(e, r[0x350], [], self.par[r[0x240] :][: r[0x220] + 1][None])

    def matrix(self, e, r, launch):
        state = self.state[e]
        if launch == 0x2000000:
            loops = [(r[0x270 + 16 * i], r[0x2B0 + 16 * i]) for i in range(4)]
            if r[0x240] == 35:
                blocks, g = (r[0x350] & 15) + 1, (r[0x350] >> 4) + 1
                assert blocks * g <= 32
                # a run is 36 bytes, but the last block of a row holds fewer
                ks = r[0x360].bit_length() or 36
                n = blocks * 36 - (36 - ks)
                stride = r[0x270] // 16 if g > 1 else r[0x270 if blocks == 1 else 0x280]
                assert stride == n
                end = r[0x260] + g * 16 * n
                assert (-end // 32) & 0x3FF == r[0x330]
                assert end % 32 == 0
                state["high"] = bool(r[0x370] & 0x20)  # signed bytes, else unsigned
                kind = "i1" if state["high"] else "u1"
                w = self.load(e, r[0x260], n, [(n, 16 * g - 1)], kind)
                state["w"] = w.astype(int)
            else:
                assert r[0x370] == 0x50818 and not any(m for _, m in loops)
                state["rq"] = self.load(e, r[0x260], r[0x240] + 1, [], "<f4")[0]
            return
        w, high = state["w"], bool(r[0x3A0] & 0x10000000)
        assert high == state["high"]
        lift = 0 if r[0x3A0] & 0x80000000 else 32768  # unsigned codes minus 32768
        g, rows = (r[0x3C0] >> 24) + 1, (r[0x3C0] & 0xFFFFFF) + 1
        assert len(w) == 16 * g
        first = r[0x480] == 0x80
        size, at, base = (r[t] for t in ((0xCD0, 0xCF0, 0xD00) if first else (0xBB0, 0xBD0, 0xBE0)))  # fmt: skip
        n = r[(0xD40 if first else 0xC20)] + 1
        x = (
            self.load(e, at, size + 1, [(base, n - 1)], "<i2")
            .reshape(rows, -1)
            .astype(int)
            + lift
        )
        # Raw sums of a long row do not fit 32 bits, so each pass must scale its own
        # (it loads its own multipliers). The format of the sums is not known: float32
        # stands in for it, with the output's zero point added at the end.
        bias, scale = state["rq"].reshape(2, -1).astype(float)
        total = x.astype(np.int64) @ w.T * scale
        if not first:
            old = self.load(e, r[0xCF0], r[0xCD0] + 1, [(r[0xD00], r[0xD40])], "<f4")
            total = total + old.reshape(rows, -1)
        out = [(r[0x1070], r[0x10B0])]
        if r[0x3D0] & 0x2000000 and r[0x3D0] & 0x4000000:
            data = total.astype("<f4").reshape(r[0x10B0] + 1, -1)
        else:
            assert r[0x3D0] == 0x3010000
            data = np.clip(np.rint(total + bias), 0, 65535).astype("<u2")
        assert data.nbytes // len(data) == r[0x1040] + 1
        self.save(e, r[0x1060], out, data)

    def run(self, order):
        signals, pos = {}, [0] * len(self.qs)
        regs = [defaultdict(int) for _ in self.qs]
        self.state = defaultdict(dict)
        while True:
            for e in order:
                start = pos[e]
                while pos[e] < len(self.qs[e]):
                    verb, _, reg, val = self.qs[e][pos[e]]
                    if verb == lg.A2 and val & 0xF == 3:
                        key = (val >> 20, val >> 4 & 0xFFFF)
                        if key not in signals:
                            break
                        self.clock[e] = np.maximum(self.clock[e], signals[key])
                    elif verb == lg.A2 and val & 0xF == 2:
                        key = (e, val >> 4 & 0xFFFF)
                        assert val >> 20 == e and key not in signals
                        signals[key] = self.clock[e].copy()
                    elif verb == lg.A7:
                        regs[e]["a7"] = val
                    elif verb in (lg.A1, lg.A8):
                        regs[e][reg] = val
                    pos[e] += 1
                    if verb == lg.A9:
                        kind = self.kinds[e]
                        if kind == 0:
                            self.matrix(e, regs[e], regs[e][lg.STROBE[0]])
                        else:
                            {2: self.main, 1: self.copy3, 4: self.copy4}[kind](
                                e, regs[e]
                            )
                        self.clock[e][e] = self.jobs[e]
                        self.jobs[e] += 1
                        break
                if pos[e] != start:
                    break
            else:
                break
        assert all(p == len(q) for p, q in zip(pos, self.qs)), "deadlock"
        assert (self.written == 1).all(), "an output byte is not written exactly once"
        return self.io[self.out].view("<f4").reshape(self.shape)


NATIVE_COUNT = 24
SHAPES = [(1, 16, 1), (1, 64, 32), (3, 48, 80), (16, 16, 16), (17, 576, 33)]
SHAPES += [(4, 592, 16), (5, 1808, 100), (64, 128, 300), (8, 1024, 64), (2, 64, 1100)]
SHAPES += [(64, 2048, 64), (64, 64, 600), (128, 1168, 90)]


def program(rows, k, n, cores=1):
    rng = np.random.default_rng([rows, k, n])
    a = rng.uniform(-1, 0.8, (rows, k)).astype("f4")
    b = rng.uniform(-0.7, 0.95, (k, n)).astype("f4")
    b[0, 0] = 1  # the largest code
    cal = mg.calibrate(a, b)
    qs, words, outs = mg.matmul_queues(rows, k, n, cal, cores=cores)
    return a, b, cal, qs, ng.io_words(mg.requant_words(cal, outs), words)


@pytest.mark.parametrize("cores", [1, 3])
@pytest.mark.parametrize("rows, k, n", SHAPES)
def test_queues_compute_the_product_without_races(rows, k, n, cores):
    a, b, cal, qs, par = program(rows, k, n, cores)
    want, engines = mg.simulate(a, b, cal), list(range(len(qs)))
    mixed = np.random.default_rng(n).permutation(engines).tolist()
    for order in (engines, engines[::-1], mixed):
        got = Machine(qs, par, (b, a), (rows, n), cores).run(order)
        assert np.abs(got - want).max() / cal["y"][0] < 1.01


@pytest.mark.parametrize("n", [1, 16, 33, 64, 100, 2048])
def test_cores_share_all_columns(n):
    parts = mg.shares(n, 16, 3)
    assert [i for at, m in parts for i in range(at, at + m)] == list(range(n))
    assert all(at % 16 == 0 for at, m in parts if m)


@pytest.mark.parametrize("rows, k, n", SHAPES)
def test_model_decodes_to_its_queues(rows, k, n):
    cal = {"a": (2e-4, 0), "b": (3e-4, 0), "y": (1e-2, 30000)}
    model = mg.matmul_model(rows, k, n, cal)  # raises if the blob is not read back
    assert [i.name for i in model.graph.input] == ["a", "b"]


@pytest.mark.parametrize("shape", [(129, 64, 8), (1, 8, 8), (1, 24, 8), (1, 8208, 8)])
def test_shapes_out_of_range_are_refused(shape):
    cal = {"a": (1, 0), "b": (1, 0), "y": (1, 0)}
    with pytest.raises(ValueError, match="rows, k a multiple"):
        mg.matmul_queues(*shape, cal)


def test_unsigned_inputs_are_refused():
    cal = {"a": (1, 0), "b": (1, 7), "y": (1, 0)}
    with pytest.raises(ValueError, match="zero point 0"):
        mg.matmul_queues(1, 64, 8, cal)


@pytest.mark.parametrize("cores", [1, 3])
def test_every_missing_wait_is_caught(cores):
    """Without any one of the waits (but the closing ones) there is a race."""
    a, b, _, qs, par = program(65, 64, 1700, cores)
    want = Machine(qs, par, (b, a), (65, 1700), cores).run(range(len(qs)))
    waits = [
        (e, i)
        for e, q in enumerate(qs)
        for i, r in enumerate(q)
        if r[0] == lg.A2 and r[3] & 0xF == 3
    ]
    closing = [w for w in waits if w[0] == 0][1 - len(qs) :]
    caught = 0
    for e, i in [w for w in waits if w not in closing]:
        cut = [list(q) for q in qs]
        del cut[e][i]
        try:
            for order in (range(len(qs)), range(len(qs))[::-1]):
                with np.errstate(all="ignore"):
                    got = Machine(cut, par, (b, a), (65, 1700), cores).run(order)
                assert (got == want).all()
        except Race:
            caught += 1
    assert caught == len(waits) - len(closing)


ADDRESSES = {0x220, 0x230, 0x260, 0x300, 0x310, 0x320, 0x330, 0xBD0, 0xCF0, 0x1060}


def matrix_jobs(segs) -> set[str]:
    """The registers of the matrix engines' jobs, without addresses: each load, and
    each multiplication with those of its second read port only if it has one."""
    out = set()
    for e in (0, 1):
        regs = {}
        for verb, _, reg, val in segs[e]:
            if verb in (lg.A1, lg.A8):
                regs[reg] = val
            if verb != lg.A9:
                continue
            code, second = regs[0x220], regs.get(0x480) != 0x80
            for part, first, last in (
                (0x2000000, 0, 0x380),
                (0x1000000, 0x380, 0x2000),
            ):
                if code & part:
                    job = {
                        f"{t:x}": v
                        for t, v in sorted(regs.items())
                        if first <= t < last and t not in ADDRESSES
                        and (second or not 0xBA0 <= t < 0xCC0)
                    }  # fmt: skip
                    out.add(json.dumps(job))
    return out


def test_fixture_covers_the_range():
    assert len(NATIVES) == NATIVE_COUNT


@pytest.mark.parametrize("e", NATIVES, ids=lambda e: e["name"])
def test_matrix_jobs_against_the_native_build(e):
    """Jobs of the same size have the same registers as Pulsar2's. The generator
    cuts some shapes its own way: ``e["own"]`` of its jobs have no native twin."""
    op, rows, k, *_ = ns.parse_name(e["name"])
    qs, _, _ = mg.matmul_queues(rows, k, int(op[6:]), e["cal"])
    jobs = matrix_jobs(qs)
    assert len(jobs - set(e["jobs"])) == e["own"]
