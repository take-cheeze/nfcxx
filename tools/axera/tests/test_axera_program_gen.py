"""``tools/axera/program_gen.py`` on the engine model of ``test_axera_matmul_gen.py``,
extended by the Softmax jobs (no Docker, no device)."""

import os
import sys

import numpy as np
import pytest

HERE = os.path.dirname(os.path.abspath(__file__))
sys.path[:0] = [HERE, os.path.join(HERE, "..")]

import linear_gen as lg
import norm_gen as ng
import program_gen as pg
from test_axera_matmul_gen import Machine, Race, f32

CASES = [(1, 16, 32, 16), (2, 5, 64, 48), (3, 64, 256, 64), (1, 7, 608, 32)]
CASES += [(2, 64, 2048, 64)]


class Joined(Machine):
    """The first Softmax job leaves its input behind; the second computes it all."""

    def main(self, e, r):
        if r[0xDF0] not in (0x16D224, 0x16D100) or r[0x160] != 0x100501:
            return super().main(e, r)
        assert r[0x7C0] == 0
        loops, out = [(r[0x2D0], r[0x310])], [(r[0x740], r[0x780])]
        x = self.load(e, r[0x2C0], r[0x2A0] + 1, loops, "<u2")
        if r[0xDF0] == 0x16D224:
            self.s_x = f32(r[0xF50])
        else:
            cal = {"a": (self.s_x, 0), "y": (1 / f32(r[0xF50]), 0)}
            y = ng.simulate_softmax(x * np.float64(self.s_x), cal) * f32(r[0xF50])
            shift = {4: 0, 5: 32768}[r[0x1B50]]
            assert (-r[0x1B10]) & 0xFFFFFFFF == shift
            x = (np.rint(y).astype(int) - shift).astype("<i2" if shift else "<u2")
        self.save(e, r[0x730], out, x)


def program(case, cores=1):
    x, scale = pg.random_inputs(np.random.default_rng(case), *case)
    cal, io = pg.calibrate(x, scale), pg.attention_io(*case)
    qs, par = pg.compile_queues(pg.attention(*case, scale, cal), *io, cores)
    return qs, par, [x[t] for t, _ in io[0]], pg.simulate(x, scale, cal), cal


@pytest.mark.parametrize("cores", [1, 3])
@pytest.mark.parametrize("case", CASES)
def test_joined_attention_computes_without_races(case, cores):
    qs, par, inputs, want, cal = program(case, cores)
    engines = list(range(len(qs)))
    mixed = np.random.default_rng(case).permutation(engines).tolist()
    # A tie in the scores moves a weight by a code or more, and one code of a weight
    # is worth this many steps of the output:
    step = np.abs(inputs[2]).max() * cal["w"][0] / cal["y"][0]
    for order in (engines, engines[::-1], mixed):
        got = Joined(qs, par, inputs, want.shape, cores).run(order)
        off = np.abs(got - want) / cal["y"][0]
        assert off.max() < 2 + 8 * step
        assert off.mean() < 1


@pytest.mark.parametrize("cores", [1, 3])
def test_every_missing_wait_is_caught(cores):
    qs, par, inputs, want, _ = program((4, 16, 1024, 32), cores)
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
