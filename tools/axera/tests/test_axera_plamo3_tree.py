"""plamo3/common.py's draft trees without a card: a stand-in model that hashes exactly the (position, token) set a row's
mask shows it must decode to plain greedy's tokens, whatever the draft heads guess."""

import importlib.util
import os
import random
import sys

import numpy as np
import pytest

HERE = os.path.dirname(os.path.abspath(__file__))
D = os.path.join(HERE, "..", "plamo3")


@pytest.fixture(scope="module")
def K():
    sys.path.insert(0, D)
    spec = importlib.util.spec_from_file_location("plamo3_ax_common", os.path.join(D, "common.py"))
    mod = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(mod)
    sys.path.remove(D)
    return mod


def choose(visible):
    return random.Random(repr(sorted(visible))).randrange(50)


def test_block_mask_is_the_chain_tree(K):
    for p, rows in ((0, 1), (5, 1), (0, 8), (9, 32)):
        assert np.array_equal(K.block_mask(p, rows), K.tree_mask(list(range(p)), list(range(-1, rows - 1)), rows))


@pytest.mark.parametrize("quality", [0.0, 0.5, 1.0])
def test_tree_decoding_is_greedy(K, quality):
    R, rng = 32, random.Random(1)
    prompt = [rng.randrange(50) for _ in range(7)]
    want = list(prompt)
    for _ in range(40):
        want.append(choose(list(enumerate(want))))
    cache = {i: (i, t) for i, t in enumerate(prompt)}  # slot -> what was written there
    seen, base, at, seq, passes = list(range(7)), 7, 7, prompt + [want[7]], 0
    while len(seq) < len(want):
        true = want[len(seq) : len(seq) + 2] + [0, 0]
        g = np.array([[t if rng.random() < quality else rng.randrange(50)] + [rng.randrange(50) for _ in range(3)] for t in true[:2]])
        tokens, parents = K.draft_tree(g, 7)
        tokens, parents = [seq[-1]] + tokens, [-1] + parents
        depth = []
        for q in parents:
            depth.append(0 if q < 0 else depth[q] + 1)
        mask = K.tree_mask(seen, parents, R)
        first = K.CL + 1 - R
        rows = [(at + d, t) for d, t in zip(depth, tokens)]
        choice = [
            choose([cache[c] for c in np.flatnonzero(mk[:first] == 0)] + [rows[q] for q in np.flatnonzero(mk[first:] == 0)])
            for mk in mask[: len(tokens)]
        ]
        cache.update({base + r: x for r, x in enumerate(rows)})
        path = K.accept(tokens, parents, choice)
        seq += [choice[r] for r in path]
        seen += [base + r for r in path]
        base, at, passes = base + path[-1] + 1, at + len(path), passes + 1
    assert seq[: len(want)] == want
    if quality == 1.0:
        assert passes < 40 / 2.5


class SharedCache:
    """A stand-in for run_bulk.py's pass over one shared cache: the cache holds (position, token, text) per slot, a pass
    writes all of its rows, and a row's token hashes the (position, token) pairs it sees. A row that sees another text's
    slot or row, or not exactly one token at each position before its own, fails. A slot overwritten while in use shows
    up as a wrong token later."""

    def __init__(self, rows, slots):
        self.rows, self.cache = rows, [None] * slots
        self.passes = 0

    def step(self, spec, want, base):
        assert len(spec) == self.rows and base + self.rows <= len(self.cache)
        out = {}
        for r, row in enumerate(spec):
            if row is None:
                continue
            _, p, i, cols, block = row
            assert r in block
            seen = [self.cache[c] for c in cols] + [(spec[b][1], spec[b][0], spec[b][2]) for b in block]
            assert all(v is not None and v[2] in (i, -1) for v in seen), "a row sees another text's slot or row"
            assert sorted(q for q, _, _ in seen) == list(range(p + 1)), "a row must see one token at each position up to its own"
            if r in want:
                out[r] = 2 + choose({(q, u) for q, u, _ in seen})
        assert set(out) == set(want)
        for r, row in enumerate(spec):
            self.cache[base + r] = None if row is None else (row[1], row[0], row[2])
        self.passes += 1
        return out


@pytest.mark.parametrize("lanes,slots,rows", [(1, 255, 8), (6, 255, 8), (32, 1024, 32), (32, 160, 16), (8, 1024, 64), (16, 400, 32)])
def test_bulk_decode_gives_each_text_its_tokens_alone(K, lanes, slots, rows):
    rng = random.Random(lanes * slots)
    prompts = [[rng.randrange(2, 50) for _ in range(rng.randrange(3, 30))] for _ in range(20)]
    alone = {}
    for i in range(len(prompts)):
        out, _ = K.bulk_decode(SharedCache(rows, slots).step, prompts, [i], 1, rows, slots, 25)
        alone.update(out)
    model = SharedCache(rows, slots)
    outs, st = K.bulk_decode(model.step, prompts, list(range(len(prompts))), lanes, rows, slots, 25)
    assert outs == alone
    assert st["passes"] == model.passes
    if lanes > 1:
        assert st["rows_per_pass"] > 2


@pytest.mark.parametrize("lanes,slots,rows", [(1, 255, 8), (32, 1024, 32), (32, 160, 16), (16, 400, 32)])
def test_bulk_decode_with_a_shared_prompt_start(K, lanes, slots, rows):
    """The prompts' common start is computed once and seen by every text: same tokens, fewer rows."""
    rng = random.Random(lanes + slots)
    start = [rng.randrange(2, 50) for _ in range(6)]
    prompts = [start + [rng.randrange(2, 50) for _ in range(rng.randrange(1, 24))] for _ in range(20)]
    order = list(range(len(prompts)))
    plain, st0 = K.bulk_decode(SharedCache(rows, slots).step, prompts, order, lanes, rows, slots, 25)
    model = SharedCache(rows, slots)
    outs, st = K.bulk_decode(model.step, prompts, order, lanes, rows, slots, 25, shared=6)
    assert outs == plain
    assert st["passes"] == model.passes
    assert model.cache[:6] == [(q, start[q], -1) for q in range(6)]  # never freed or overwritten with another text
    if lanes > 1:
        assert st["passes"] < st0["passes"]


def test_bulk_rows_takes_the_wide_pass_for_short_texts_only(K):
    """Sizes of bulk.txt and bulk_long.txt (prompts of 25 and 43 tokens, 8 shared) and the pass times measured on the card."""
    choices = {64: (211, 32), 128: (325, 64)}
    short = [[1] * 8 + [2] * (14 + i % 7) for i in range(256)]
    long_ = [[1] * 8 + [2] * (30 + i % 11) for i in range(128)]
    assert K.bulk_rows(short, choices, 2048, 96, 8) == 128
    assert K.bulk_rows(long_, choices, 2048, 96, 8) == 64
    assert K.bulk_rows(short[:8], choices, 2048, 96, 8) == 64  # too few texts to fill 128 rows
