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
