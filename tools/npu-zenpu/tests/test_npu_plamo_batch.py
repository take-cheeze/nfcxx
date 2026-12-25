"""plamo_batch.translate()'s scheduler against a fake NPU whose next token depends only on a sequence's own tokens."""
import os
import random
import sys
import types

import numpy as np
import pytest

HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, os.path.join(HERE, "..", "dpu-probes"))
sys.path.insert(0, os.path.join(HERE, "..", "plamo3"))
V, STOP = 50, 1


@pytest.fixture(scope="module")
def B():
    """plamo_batch, with plamo_decode (which needs the compiler's sources) stubbed while it is imported."""
    stub, old = types.ModuleType("plamo_decode"), sys.modules.get("plamo_decode")
    stub.P = types.SimpleNamespace(STOP=(STOP,), BOS=1)
    sys.modules["plamo_decode"] = stub
    try:
        import plamo_batch
        yield plamo_batch
    finally:
        sys.modules.pop("plamo_batch", None)
        sys.modules.pop("plamo_decode")
        if old is not None:
            sys.modules["plamo_decode"] = old


class Fake:
    """Checks what a pass is given: rows, free slots, and that every row's sequence has all its earlier positions."""
    SHARED = -2

    def __init__(self, rows, pool, length):
        self.meta, self.n, self.length, self.slots, self.fed = {"rows": rows}, pool, length, {}, []

    def pool(self):
        return self.n

    def feed_rows(self, rows, want):
        assert 0 < len(rows) <= self.meta["rows"]
        self.fed.append(len(rows))
        out = []
        for j, (seq, pos, tok, slot) in enumerate(rows):
            assert 0 <= slot < self.n and slot not in self.slots
            self.slots[slot] = (seq, pos, tok)
            if j in want:
                mine = sorted((p, t) for q, p, t in self.slots.values() if q in (seq, self.SHARED))
                assert [p for p, _ in mine] == list(range(pos + 1))
                text = [t for _, t in mine]
                lg = np.zeros(V, np.float32)
                lg[STOP if pos + 1 >= self.length(text) else 2 + sum(text) * 7 % (V - 2)] = 1
                out.append(lg)
        return out

    def release(self, seq):
        self.slots = {k: v for k, v in self.slots.items() if v[0] != seq}


def prompts(n, seed=0, lo=10, hi=60):
    r = random.Random(seed)
    return [[2, 3, 4, 5] + [6 + i % 40, 6 + i // 40] + [r.randrange(2, V) for _ in range(r.randrange(lo, hi))]
            for i in range(n)]


def test_fits(B):
    assert B.fits([[10, 5, 0]], 4, 14) and not B.fits([[10, 5, 0]], 4, 13)
    # two sequences whose needs add up to 22 slots, but the first ends (and frees 11) before the second has fed much
    assert B.fits([[0, 1, 10], [10, 1, 0]], 2, 12)
    assert not B.fits([[0, 9, 10], [10, 1, 0]], 2, 12)


@pytest.mark.parametrize("growth,speedup", [(0.5, 4), (1.0, 3), (3.0, 1.4)])  # output length for the input's: the
def test_tokens_do_not_depend_on_the_schedule(B, growth, speedup):  # forecast starts at 1; at 3 two or three fit
    ps = prompts(40)
    # the length depends on the prompt's first tokens, so that it is the sequence's own
    lens = {tuple(p[:6]): int(len(p) * (1 + growth)) for p in ps}
    make = lambda: Fake(16, 330, lambda text: lens[tuple(text[:6])])  # noqa: E731
    alone = B.translate(make(), ps, 200, 1, 4)
    npu = make()
    together = B.translate(npu, ps, 200, 32, 4)
    assert together[0] == alone[0]
    assert together[2] < alone[2] / speedup
    assert not npu.slots


def test_rows_are_filled(B):
    ps = prompts(200, lo=20, hi=45)
    lens = {tuple(p[:6]): int(4 + 1.8 * (len(p) - 4)) for p in ps}
    npu = Fake(32, 1024, lambda text: lens[tuple(text[:6])])
    B.translate(npu, ps, 120, 32, 4)
    body = npu.fed[: len(npu.fed) * 4 // 5]  # the last sequences have no others beside them
    assert np.mean(body) > 0.93 * 32


def test_a_text_too_long_is_refused(B):
    with pytest.raises(ValueError):
        B.translate(Fake(16, 100, len), prompts(2), 90, 2, 4)
