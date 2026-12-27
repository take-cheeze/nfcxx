"""``tools/axera/program_gen.py`` on the engine model of ``test_axera_matmul_gen.py``,
extended by the Softmax jobs (no Docker, no device)."""

import os
import sys

import numpy as np
import pytest

HERE = os.path.dirname(os.path.abspath(__file__))
sys.path[:0] = [HERE, os.path.join(HERE, "..")]

import graph_stitch as gs
import linear_emit as le
import linear_gen as lg
import norm_gen as ng
import program_gen as pg
import test_axera_norm_gen as norm
from test_axera_matmul_gen import Machine, Race, f32

CASES = [(1, 16, 32, 16), (2, 5, 64, 48), (3, 64, 256, 64), (1, 7, 608, 32)]
CASES += [(2, 64, 2048, 64)]


class Joined(Machine):
    """The engine model of the MatMul test, with the main engine's jobs of the norm test
    and the matrix engines' jobs of the linear layers."""

    in_place = False  # outputs are written in part

    def __init__(self, qs, par, inputs, out_shape, cores=1, more=(), types=None):
        """``more``: the shapes of further outputs, of 16-bit codes but for ``types``."""
        super().__init__(qs, par, inputs, out_shape, cores)
        types = types or ["<i2"] * len(more)
        self.types = types
        self.io += [np.zeros(int(t[2]) * int(np.prod(s)), np.uint8) for s, t in zip(more, types)]  # fmt: skip
        self.more = more
        self.wrote_io = [np.zeros(x.size, int) for x in self.io]

    def run(self, order):
        y = super().run(order)
        first = self.out + 1
        assert self.in_place or all((n == 1).all() for n in self.wrote_io[first:])
        parts = zip(self.io[first:], self.more, self.types, strict=True)
        codes = [x.view(t).reshape(s) for x, s, t in parts]
        return (y, *codes) if codes else y

    # -- main engine

    def read(self, slot, at, size, runs, seen, dtype):
        e = self.busy
        if slot == 0:
            return self.load(e, at, size, runs, dtype)
        i = self._index(at, size, runs)
        if slot == gs.slot_params_blob(len(self.io)):
            return self.par[i].view(dtype)
        buf, start = self.io_at(e, slot, seen)
        return buf[i - at + start].view(dtype)

    def store(self, slot, at, data, stride, more, seen):
        e = self.busy
        if slot == 0:
            return self.save(e, at, [(stride, more)], data)
        buf, start = self.io_at(e, slot, seen)
        i = self._index(start, data.shape[1], [(stride, more)])
        buf[i] = data
        which = (slot - 1) // 2
        (self.written if which == self.out else self.wrote_io[which])[i] += 1

    def main(self, e, r):
        self.busy = e
        core, ctl = r[0xDF0], r[0x160]
        if r[0xC10] == 0x20 or (ctl == 0x100501 and core == 0x1451A4):
            return super().main(e, r)  # the byte planes
        if r[0x1A60] == 0xA and r[0x1B50] == 5 and ctl == 0x100101 and core == 0x145000:
            return super().main(e, r)  # QUANT to signed codes
        if core in (0x16D224, 0x16D100) and ctl == 0x100501:
            return self.softmax(e, r)
        if ctl == 0x100101 and core == 0x145000 and (r[0x1A60], r[0x1B50] < 6) == (4, True):  # fmt: skip
            return self.recode(e, r)
        return norm.Machine.main_job(self, r)

    def recode(self, e, r):
        assert r[0x7C0] == 0 and r[0xC10] == 0x480
        loops, out = [(r[0x2D0], r[0x310])], [(r[0x740], r[0x780])]
        x = self.load(e, r[0x2C0], r[0x2A0] + 1, loops, "<u2").astype(float)
        zp = int(np.array(r[0x1B10], "<u4").view("<i4"))
        y = np.rint((x - r[0x1A90]) * f32(r[0xF50])) + zp
        if r[0x1B50] == 5:
            self.save(e, r[0x730], out, np.clip(y, -32768, 32767).astype("<i2"))
        else:
            self.save(e, r[0x730], out, np.clip(y, 0, 65535).astype("<u2"))

    def softmax(self, e, r):
        """The first job leaves its input behind; the second computes it all."""
        assert r[0x7C0] == 0
        loops, out = [(r[0x2D0], r[0x310])], [(r[0x740], r[0x780])]
        x = self.load(e, r[0x2C0], r[0x2A0] + 1, loops, "<u2")
        if r[0xDF0] == 0x16D224:
            # inherited; the card gives wrong weights with other values
            assert (r[0x1B10], r[0x1B50], r[0xDC0]) == (0, 4, 0)
            assert not any(r[t] for t in range(0xFD0, 0x1050, 0x10))
            self.state[e]["s_x"] = f32(r[0xF50])
        else:
            s_x = self.state[e]["s_x"]
            cal = {"a": (s_x, 0), "y": (1 / f32(r[0xF50]), 0)}
            y = ng.simulate_softmax(x * np.float64(s_x), cal) * f32(r[0xF50])
            shift = {4: 0, 5: 32768}[r[0x1B50]]
            assert (-r[0x1B10]) & 0xFFFFFFFF == shift
            x = (np.rint(y).astype(int) - shift).astype("<i2" if shift else "<u2")
        self.save(e, r[0x730], out, x)

    # -- copy engines: loads of graph inputs, the transposition of the norm

    def copy4(self, e, r):
        if r[0x340]:
            return self.store_io(e, r)
        if r[0x230] == gs.slot_params_blob(len(self.io)):
            return super().copy4(e, r)
        data = self.io[(r[0x230] - 1) // 2][r[0x240] :][: r[0x220] + 1]
        assert data.size == r[0x220] + 1
        self.save(e, r[0x350], [], data[None])

    def store_io(self, e, r):
        data = self.load(e, r[0x240], r[0x220] + 1, [], np.uint8)[0]
        at, name = r[0x350], (r[0x340] - 1) // 2
        self.io[name][at : at + data.size] = data
        self.wrote_io[name][at : at + data.size] += 1

    def copy3(self, e, r):
        if r[0x4D0] == 0x1000210 and r[0x190] == 32 * (r[0x1E0] + 1) and r[0x1A0] == 32 and r[0x4E0] == r[0x510] and self.turns_whole(r):  # fmt: skip
            rows, stride = r[0x1D0] + 1, r[0x190]
            x = self.load(e, r[0x180], stride, [(stride, rows - 1)], "<u2")
            return self.save(e, r[0x3B0], [], np.ascontiguousarray(x.T).reshape(1, -1))
        return super().copy3(e, r)

    @staticmethod
    def turns_whole(r) -> bool:
        return r[0x390] not in (511, 31)

    # -- matrix engines: a load fills the next of two banks, so a launch can compute
    # with one while it loads the other

    def matrix(self, e, r, launch):
        state = self.state[e]
        linear = r[0x370] in (0x40018, 0x4005C, 0x40010, 0x40054)
        if not linear:
            return super().matrix(e, r, launch)
        assert not any(r[t] for t in (0x300, 0x310, 0x320, 0x330))
        if launch & 0x1000000:
            self.product(e, r, *state["banks"].pop(0))
        if launch & 0x2000000:
            size, twice = r[0x240] + 1, r[0x370] == 0x40054 and r[0x350] >> 4
            if r[0x370] == 0x40010 and r[0x350] >> 8:
                # 16 biases or multipliers and 16 that are not used, twice each
                assert (size, r[0x270], r[0x2B0]) == (128, 64, 3)
                f = self.load(e, r[0x260], 64, [(64, 3)], "<f4").reshape(2, 32)
                state["next"] = f.astype(float)
                return
            # weights of 2 x 32 outputs: 16 of each are used, the first half
            data = self.load(e, r[0x260], size >> twice, [], np.uint8)[0]
            if r[0x370] in (0x40018, 0x40010):
                state["next"] = data.view("<f4").reshape(2, -1).astype(float)
            elif r[0x370] == 0x40054:
                blocks = (r[0x350] & 15) + 1
                if twice:
                    t = data.reshape(8, blocks, 2, 2, 18).transpose(2, 0, 3, 1, 4)
                else:
                    t = data.reshape(16, blocks, 2, 18).transpose(0, 2, 1, 3)
                t = t.reshape(32, -1)
                w = np.stack([t & 15, t >> 4], -1).reshape(32, -1).astype(int) - 8
                state.setdefault("banks", []).append((state.pop("next"), w, 0x2205))
                assert len(state["banks"]) <= 2
            else:
                blocks, whole = (r[0x350] & 15) + 1, r[0x350] >> 4
                t = data.reshape(16, blocks, 1 + whole, 2, 18)
                low, high = t[:, :, :, 0], t[:, :, :, 1]
                w = np.stack([low & 15 | (high & 15) << 4, low >> 4 | high >> 4 << 4], -1)  # fmt: skip
                w = w.transpose(2, 0, 1, 3, 4).reshape(16 * (1 + whole), -1)
                state.setdefault("banks", []).append((state.pop("next"), w.astype(int) - 128, 0x3205))
                assert len(state["banks"]) <= 2

    def product(self, e, r, requant, w, mode):
        rows, first = (r[0x3C0] & 0xFFFFFF) + 1, r[0x480] == 0x80
        size, at, base, n = (r[t] for t in ((0xCD0, 0xCF0, 0xD00, 0xD40) if first else (0xBB0, 0xBD0, 0xBE0, 0xC20)))  # fmt: skip
        x = self.load(e, at, size + 1, [(base, n)], "<u2").reshape(rows, -1)
        bias, scale = requant
        assert len(w) == len(scale)
        assert r[0x390] & 0x3FFF == mode
        used = x.shape[1]
        assert (w[:, used:] == 0).all()
        total = (x.astype(np.int64) @ w[:, :used].T) * scale
        if not first:
            if mode == 0x2205 and r[0x3D0] >> 16 == 0x601:
                assert (r[0xCD0] + 1, r[0xD00], r[0xD40]) == (256, 256 * (rows > 1), rows - 1)  # fmt: skip
                # the engine reads the 64 bytes between them as well
                old = self.load(e, r[0xCF0], 64, [(128, 2 * rows - 1)], "<f4")
                old = old.reshape(rows, 32)
            else:
                old = self.load(e, r[0xCF0], r[0xCD0] + 1, [(r[0xD00], r[0xD40])], "<f4")
            total = total + old
        out = [(r[0x1070], r[0x10B0])]
        if r[0x3D0] >> 16 in (0x600, 0x601):
            assert mode != 0x2205 or r[0x3C0] >> 24 == 1
            data = total.astype("<f4").reshape(r[0x10B0] + 1, -1)
        else:
            assert r[0x3D0] >> 16 in (0x300, 0x301)
            data = np.clip(np.rint(total + bias), 0, 65535).astype("<u2")
            data = data[:, : (r[0x1040] + 1) // 2]
        assert data.nbytes // len(data) == r[0x1040] + 1
        self.save(e, r[0x1060], out, data)


def program(case, cores=1, codes=False):
    x, scale = pg.random_inputs(np.random.default_rng(case), *case)
    cal, io = pg.calibrate(x, scale), pg.attention_io(*case)
    attention = pg.attention(*case, scale, cal, codes)
    qs, par = pg.compile_queues(
        attention, *io, cores, dict.fromkeys("kv", 2) if codes else None
    )
    given = x | ({t: pg.signed_codes(x[t], cal[t]) for t in "kv"} if codes else {})
    return qs, par, [given[t] for t, _ in io[0]], pg.simulate(x, scale, cal), cal


@pytest.mark.parametrize("codes", [False, True])
@pytest.mark.parametrize("cores", [1, 3])
@pytest.mark.parametrize("case", CASES)
def test_joined_attention_computes_without_races(case, cores, codes):
    qs, par, inputs, want, cal = program(case, cores, codes)
    engines = list(range(len(qs)))
    mixed = np.random.default_rng(case).permutation(engines).tolist()
    # A tie in the scores moves a weight by a code or more, and one code of a weight
    # is worth this many steps of the output:
    step = 32768 * cal["v"][0] * cal["w"][0] / cal["y"][0]
    for order in (engines, engines[::-1], mixed):
        got = Joined(qs, par, inputs, want.shape, cores).run(order)
        off = np.abs(got - want) / cal["y"][0]
        assert off.max() < 2 + 8 * step
        assert off.mean() < 1


@pytest.mark.parametrize("cores, codes", [(1, False), (3, False), (1, True), (3, True)])
def test_every_missing_wait_is_caught(cores, codes):
    qs, par, inputs, want, _ = program((4, 16, 1024, 32), cores, codes)
    waits = [
        (e, i)
        for e, q in enumerate(qs)
        for i, r in enumerate(q)
        if r[0] == lg.A2 and r[3] & 0xF == 3
    ]
    closing = [w for w in waits if w[0] == 0][1 - len(qs) :]
    for e, i in [w for w in waits if w not in closing]:
        cut = [list(q) for q in qs]
        del cut[e][i]
        with pytest.raises(Race), np.errstate(all="ignore"):
            for order in (range(len(qs)), range(len(qs))[::-1]):
                Joined(cut, par, inputs, want.shape, cores).run(order)


def test_model_reads_back():
    x, scale = pg.random_inputs(np.random.default_rng(0), 2, 16, 64, 32)
    model = pg.attention_model(2, 16, 64, 32, scale, pg.calibrate(x, scale))
    assert [i.name for i in model.graph.input] == ["k", "q", "v"]


IO = [("a", [16, 16]), ("b", [16, 16])], [("y", [16, 16])]


def refused(use, match):
    with pytest.raises(ValueError, match=match):
        pg.compile_queues(use, *IO)


def test_unsigned_codes_are_not_multiplied():
    def use(p):
        a, b = (p.load(t, (16, 16), (1e-3, 0)) for t in "ab")
        p.matmul(p.softmax(p.matmul(a, b, (1e-2, 30000)), 1 / 65535), b, (1, 0))

    refused(use, "signed")


def test_shifted_codes_are_not_stored():
    def use(p):
        a, b = (p.load(t, (16, 16), (1e-3, 0)) for t in "ab")
        s = p.matmul(a, b, (1e-2, 30000))
        p.store("y", p.softmax(s, 1 / 65535, shifted=True))

    refused(use, "only unsigned")


def test_elements_outside_a_tensor_are_refused():
    refused(lambda p: p.load("a", (16, 16), (1e-3, 0), at=16), "outside")


def test_too_small_memory_is_not_used_again():
    def use(p):
        p.load("b", (16, 16), (1, 0), into=p.load("a", (1, 16), (1, 0)))

    refused(use, "too small")


def mlp(rows, k, half, cores, seed=0):
    rng = np.random.default_rng([seed, rows, k, half])
    x = rng.standard_normal((rows, k)).astype("f4")
    w_in = (rng.standard_normal((k, 2 * half)) / k**0.5).astype("f4")
    w_out = (rng.standard_normal((half, k)) / half**0.5).astype("f4")
    g_in, g_out = (rng.uniform(0.5, 1.5, k).astype("f4") for _ in range(2))
    args = w_in, w_out, g_in, g_out, 1e-5
    cal = pg.calibrate_mlp(x, *args)
    program = pg.mlp(rows, *args, cal)
    qs, par = pg.compile_queues(program, [("x", [rows, k])], [("y", [rows, k])], cores)
    rounded = []
    for w in (w_in, w_out):
        codes, s_w = le.weight_codes(w)
        rounded.append(((codes.astype(int) - 128) * np.float64(s_w)[:, None]).T)
    return x, pg.mlp_values(x, *rounded, *args[2:])["y"], qs, par


@pytest.mark.parametrize("cores", [1, 3])
@pytest.mark.parametrize("rows, k, half", [(1, 64, 640), (7, 640, 1184), (20, 100, 592), (64, 48, 608)])  # fmt: skip
def test_joined_mlp_computes_without_races(rows, k, half, cores, monkeypatch):
    # a small ring, so that weights are replaced
    chunk = max(16 * 72 * -(-n // 36) + 256 for n in (k + 40, half + 40))
    monkeypatch.setattr(pg, "RING", 7 * chunk // 32 * 32)
    x, want, qs, par = mlp(rows, k, half, cores)
    engines = list(range(len(qs)))
    mixed = np.random.default_rng(rows).permutation(engines).tolist()
    for order in (engines, engines[::-1], mixed):
        got = Joined(qs, par, [x], want.shape, cores).run(order)
        assert np.linalg.norm(got - want) / np.linalg.norm(want) < 2e-3


LAYERS = [  # Shape, width of the residual stream
    (pg.Shape(1, 32, 6, 2, 32), 96),
    (pg.Shape(5, 128, 4, 4, 64), 640),
    (pg.Shape(16, 16, 6, 3, 32), 100),
    (pg.Shape(32, 304, 16, 4, 64), 256),
    (pg.Shape(1, 1200, 16, 4, 32), 96),  # planes of v in two segments
    (pg.Shape(3, 160, 8, 2, 64, recent=32), 96),
    (pg.Shape(16, 96, 5, 5, 32, recent=16), 96),  # no recent past
]


@pytest.mark.parametrize("cores", [1, 3])
@pytest.mark.parametrize("sh, width", LAYERS)
def test_decoder_attention_computes_without_races(sh, width, cores):
    w, eps, scale, x = pg.random_decoder_attention(sh, width)
    rounded = dict(w)
    for name in ("qkv", "o"):
        codes, s_w = le.weight_codes(w[name])
        rounded[name] = ((codes.astype(int) - 128) * np.float64(s_w)[:, None]).T
    cal = pg.calibrate_decoder_attention(sh, w, eps, scale, x)
    want = pg.decoder_attention_values(sh, rounded, eps, scale, x)
    ins, outs, codes = pg.decoder_attention_io(sh, width)
    program = pg.decoder_attention(sh, w, eps, scale, cal)
    qs, par = pg.compile_queues(program, ins, outs, cores, codes, 0x40000)
    given = pg.decoder_attention_inputs(sh, x, cal)
    engines = list(range(len(qs)))
    mixed = np.random.default_rng(width).permutation(engines).tolist()
    error = lambda a, b: np.linalg.norm(a - b) / np.linalg.norm(b)
    for order in (engines, engines[::-1], mixed):
        m = Joined(qs, par, [given[t] for t, _ in ins], (sh.rows, width), cores, [s for _, s in outs[1:]])  # fmt: skip
        y, k, v = m.run(order)
        assert error(y, want["y"]) < 5e-3
        assert error(k * cal["k"][0], want["k_new"]) < 5e-3
        assert error(v * cal["v"][0], want["v_new"]) < 5e-3


@pytest.mark.parametrize("cores", [1, 3])
@pytest.mark.parametrize("sh, width", LAYERS[3:6])
def test_new_positions_go_to_their_place_in_the_cache(sh, width, cores):
    """The outputs are the cache's inputs as they would be with the new positions first."""
    sh = sh._replace(in_place=True, recent=max(sh.recent, 2 * sh.rows, 16))
    w, eps, scale, x = pg.random_decoder_attention(sh, width)
    cal = pg.calibrate_decoder_attention(sh, w, eps, scale, x)
    program = pg.decoder_attention(sh, w, eps, scale, cal)
    given = pg.decoder_attention_inputs(sh, x, cal)
    run = {}
    for placed in (False, True):
        ins, outs, codes = pg.decoder_attention_io(sh._replace(in_place=placed), width)
        program = pg.decoder_attention(sh._replace(in_place=placed), w, eps, scale, cal)
        qs, par = pg.compile_queues(program, ins, outs, cores, codes, 0x40000)
        engines = list(range(len(qs)))
        mixed = np.random.default_rng(width).permutation(engines).tolist()
        for order in (engines, engines[::-1], mixed):
            types = [{1: "|u1", 2: "<i2"}[codes[n]] for n, _ in outs[1:]]
            m = Joined(qs, par, [given[t] for t, _ in ins], (sh.rows, width), cores, [s for _, s in outs[1:]], types)  # fmt: skip
            m.in_place = placed
            run[placed] = m.run(order)
            if placed:
                for n, (_, s) in zip(m.wrote_io[m.out + 1 :], outs[1:], strict=True):
                    n = n.reshape(*s[:2], -1)
                    assert (n[:, : sh.rows] == 1).all() and not n[:, sh.rows :].any()
    y, k, v = run[False]
    y1, high, low, v1 = run[True]
    n = sh.rows
    assert np.array_equal(y, y1) and np.array_equal(v, v1[:, :n])
    assert np.array_equal(high[:, :n].view("i1"), k >> 8)
    assert np.array_equal(low[:, :n], k.astype("u1"))


@pytest.mark.parametrize("rows", [16, 128])  # in the scratch window, below it
def test_fetch_into_memory_that_was_used_before(rows):
    shape, cal = (rows, 16), (1 / 32768, 0)
    ins, outs = [("a", [*shape]), ("b", [*shape])], [("y", [*shape])]

    def program(p):
        marks = p.mem.at, p.mem.scratch
        a = p.load("a", shape, cal, kind=pg.UNSIGNED)
        y = p._new(None, *shape, *cal, pg.UNSIGNED, True)  # not freed below
        half = p.mul(a, a, cal, into=p.own(y))
        p.store("y", half)
        p.release(marks)
        b = p.fetch("b", shape, cal, kind=pg.UNSIGNED)
        assert b.at == a.at
        p.recode(b, cal)

    rng = np.random.default_rng(rows)
    a = rng.uniform(0, 1, shape).astype("f4")
    b = rng.integers(0, 65536, shape).astype("<u2")
    qs, par = pg.compile_queues(program, ins, outs, 1, {"b": 2})
    engines = list(range(len(qs)))
    for order in (engines, engines[::-1]):
        got = Joined(qs, par, [a, b], shape).run(order)
        assert np.abs(got - np.float64(a) ** 2).max() < 1e-4


@pytest.mark.parametrize("inputs", [7, 8, 15])
def test_no_job_reads_the_offset_of_every_eighth_tensor(inputs):
    """The card stops at a program that does; the engine model knows nothing of it."""
    ins = [(f"a{i:02}", [16, 16]) for i in range(inputs)]

    def program(p):
        p.store("y", p.load(ins[-1][0], (16, 16), (1e-3, 0), kind=pg.UNSIGNED))

    qs, _ = pg.compile_queues(program, ins, [("y", [16, 16])])
    slots = [r[3] for q in qs for r in q if r[0] == 0xA8 and r[2] == 0x3D0]
    assert slots and not any(s and s % 16 == 0 for s in slots)


def rounded_layer(w, massive):
    """The weights as the 8-bit tables hold them; the row of ``massive`` is exact."""
    out = dict(w)
    for name in ("qkv", "o", "gate_up", "down"):
        rest = w[name].copy()
        if name in ("qkv", "gate_up"):
            rest[massive] = 0
        if name + "_scales" in w:
            continue
        codes, s_w = le.weight_codes(rest)
        out[name] = ((codes.astype(int) - 128) * np.float64(s_w)[:, None]).T
        if name in ("qkv", "gate_up"):
            out[name][massive] = w[name][massive]
    return out


@pytest.mark.parametrize("four", [False, True])
@pytest.mark.parametrize("cores", [1, 3])
@pytest.mark.parametrize("sh, width, inner, massive", [
    (pg.Shape(1, 64, 4, 2, 32), 96, 592, 0),
    (pg.Shape(5, 624, 8, 4, 32), 640, 608, 380),
    (pg.Shape(32, 96, 6, 3, 64), 592, 624, 591),
])  # fmt: skip
def test_decoder_layer_computes_without_races(sh, width, inner, massive, cores, four):
    w, eps, scale, x = pg.random_decoder_layer(sh, width, inner, massive)
    if four:
        w = pg.four_bits(w, [n for n in ("qkv", "o", "gate_up", "down") if w[n].shape[1] % 32 == 0])
    cal = pg.calibrate_decoder_layer(sh, w, eps, scale, x, massive)
    want = pg.decoder_layer_values(sh, rounded_layer(w, massive), eps, scale, x, massive)  # fmt: skip
    ins, outs, codes = pg.decoder_layer_io(sh, width)
    program = pg.decoder_layer(sh, w, eps, scale, cal, massive)
    qs, par = pg.compile_queues(program, ins, outs, cores, codes, 0x80000)
    given = pg.decoder_layer_inputs(sh, x, cal, massive)
    engines = list(range(len(qs)))
    mixed = np.random.default_rng(width).permutation(engines).tolist()
    error = lambda a, b: np.linalg.norm(a - b) / np.linalg.norm(b)
    for order in (engines, engines[::-1], mixed):
        m = Joined(qs, par, [given[t] for t, _ in ins], (sh.rows, width), cores, [s for n, s in outs[1:]], ["<f4" if n not in codes else "<i2" for n, _ in outs[1:]])  # fmt: skip
        y, c, k, v = m.run(order)
        assert error(y, want["mlp"]["y"]) < 5e-3
        # 0 but for the rounding of two sums
        assert np.abs(y[:, massive]).max() <= 2.1 * cal["mlp"]["y"][0]
        assert error(c, want["mlp"]["c_y"]) < 1e-3
        assert error(k * cal["attention"]["k"][0], want["attention"]["k_new"]) < 5e-3
        assert error(v * cal["attention"]["v"][0], want["attention"]["v_new"]) < 5e-3


@pytest.mark.parametrize("rows", [2, 5, 40])
def test_norm_of_columns(rows):
    """Each half of a tensor, in place: rows with gaps between them."""
    x = np.random.default_rng(rows).standard_normal((rows, 1280)).astype("f4")
    x *= np.linspace(1, 2, rows, dtype="f4")[:, None]
    halves = np.split(np.float64(x), 2, -1)
    want = np.concatenate([v / np.sqrt((v * v).mean(-1, keepdims=True)) for v in halves], -1)  # fmt: skip
    grid = ng.minmax16(x)
    own = {"a": grid, "unit": ng.minmax16(want)}
    cals = [pg.calibrate_norm(v, None, pg.TINY) | own for v in halves]

    def program(p):
        a = p.load("x", x.shape, grid, kind=pg.UNSIGNED, shared=True)
        for i, cal in enumerate(cals):
            half = a.columns(640 * i, 640)
            p.rms(half, None, pg.TINY, cal, into=half)
        p.store("y", a._replace(scale=cal["unit"][0], zp=cal["unit"][1]))

    io = [("x", list(x.shape))], [("y", list(x.shape))]
    for cores in (1, 3):
        qs, par = pg.compile_queues(program, *io, cores)
        y = Joined(qs, par, [x], x.shape, cores).run(list(range(len(qs))))
        assert np.abs(y - want).max() < 2e-3


def test_sum_whose_parts_cancel():
    """Grids with zeros far from the middle, whose adder offset would not fit."""
    rng = np.random.default_rng(0)
    a = rng.uniform(-14, 24, (4, 256)).astype("f4")
    b = np.where(rng.random(a.shape) < 0.5, 0, -a + rng.uniform(-1, 1, a.shape))
    b = b.astype("f4")
    b[0, 0], a[0, 0] = -78, 0
    want = np.float64(a) + b
    grids = [ng.minmax16(v) for v in (a, b)]
    shown = (6.7e-4, 23000)  # -15.4 to 28.5

    def model(cal_y):
        def program(p):
            x, y = (
                p.load(n, a.shape, g, kind=pg.UNSIGNED, shared=True)
                for n, g in zip("ab", grids, strict=True)
            )
            p.store("y", p.add(x, y, cal_y))

        shape = list(a.shape)
        return pg.compile_queues(program, [("a", shape), ("b", shape)], [("y", shape)])

    with pytest.raises(ValueError, match="offset|half an input"):
        model(shown)
    cal_y = pg.sum_grid(shown, *grids)
    y = Joined(*model(cal_y), [a, b], a.shape).run([0, 1, 2, 3, 4])
    low, high = -cal_y[1] * cal_y[0], (65535 - cal_y[1]) * cal_y[0]
    assert np.abs(y - np.clip(want, low, high)).max() < 3 * cal_y[0]


def test_nibble_table_is_what_llm_build_stores():
    """The compiler's 4-bit layers hold the same bytes for the weights; the blocks after them
    differ, as its activations are bf16."""
    import llm_int4_requant as li

    q = np.random.default_rng(0).integers(-8, 8, (32, 1100))
    ours, at, start = le.nibble_table(q, np.zeros(32), np.ones(32)), 0, 0
    for n in (2 * v for v in le.u16_segments(1100)):
        size = 16 * 36 * -(-n // 36)
        theirs = li._encode_part(q[:, start : start + n], np.ones(32), 32)[:size]
        theirs = np.frombuffer(theirs, np.uint8).reshape(2, 8, -1, 36)
        if start + n < 1100:  # rows 0 to 7 and 8 to 15 alternate
            theirs = theirs.transpose(1, 2, 0, 3)
        assert np.array_equal(ours[at : at + size], theirs.reshape(-1))
        at, start = at + size + 256, start + n
    assert at == len(ours)


def test_weights_off_the_grid_are_refused():
    w, eps, scale, x = pg.random_decoder_layer(pg.Shape(1, 64, 4, 2, 32), 96, 592, 0)
    cal = pg.calibrate_decoder_layer(pg.Shape(1, 64, 4, 2, 32), w, eps, scale, x, 0)
    w["o_scales"] = np.full(96, 0.1, "f4")
    program = pg.decoder_layer(pg.Shape(1, 64, 4, 2, 32), w, eps, scale, cal, 0)
    ins, outs, codes = pg.decoder_layer_io(pg.Shape(1, 64, 4, 2, 32), 96)
    with pytest.raises(ValueError, match="grid of the scales"):
        pg.compile_queues(program, ins, outs, 1, codes, 0x80000)


@pytest.mark.parametrize("cores", [1, 3])
def test_the_massive_channel_can_be_left_out(cores):
    sh, width = pg.Shape(3, 64, 4, 2, 32), 96
    w, eps, scale, x = pg.random_decoder_layer(sh, width, 592, width - 1)
    cal = pg.calibrate_decoder_layer(sh, w, eps, scale, x, width - 1)
    given, y = pg.decoder_layer_inputs(sh, x, cal, width - 1), {}
    for drop in (False, True):
        ins, outs, codes = pg.decoder_layer_io(sh, width, drop)
        program = pg.decoder_layer(sh, w, eps, scale, cal, width - 1, drop)
        qs, par = pg.compile_queues(program, ins, outs, cores, codes, 0x80000)
        m = Joined(qs, par, [given[t] for t, _ in ins], outs[0][1], cores, [s for _, s in outs[1:]], ["<f4" if n not in codes else "<i2" for n, _ in outs[1:]])  # fmt: skip
        y[drop] = m.run(list(range(len(qs))))[0]
    assert y[True].shape == (3, 95) and np.array_equal(y[True], y[False][:, :-1])
    with pytest.raises(ValueError, match="last channel"):
        pg.decoder_layer(sh, w, eps, scale, cal, 0, True)
