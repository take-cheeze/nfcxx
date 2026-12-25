#!/usr/bin/env python3
"""run_q8b.py's draft-tree decoding on the host, no board: TreeDecoder over a stand-in model must give plain greedy
decoding's tokens whatever the draft heads guess, and tree_inputs must show a row its sequence and its ancestors only.

The stand-in is a cache of (position, token) by slot, as the programs' KV caches are: a row's next token is a hash of what its
mask lets it see after the pass's writes, so a row that saw a rejected draft, a sibling, or a slot of an earlier sequence would
choose differently. Its draft heads guess the true continuation with some probability per head, and rubbish otherwise.

  python3 test_draft_tree.py
"""

import os
import sys
import zlib

import numpy as np

HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, HERE)
sys.path.insert(0, os.path.join(HERE, "..", "common"))
from run_q8b import DRAFT_TREE, TreeDecoder, draft_tree, tree_inputs  # noqa: E402

TOPK = 4


def choice(seen):
    """the greedy token after the (position, token) pairs a row sees; 1 (the stop token) now and then"""
    return 1 + zlib.crc32(np.array(sorted(seen), np.int64).tobytes()) % 40


class Model:
    def __init__(self, rows, cache_len, hit, seed):
        self.rows, self.cache_len, self.hit, self.rng = rows, cache_len, hit, np.random.default_rng(seed)
        self.slots = {}
        self.emb = np.arange(1000, dtype=np.float32)[:, None] * np.ones((1, 4), np.float32)

    def step(self, tokens, parents, positions, slots, seen):
        hidden, pos, mask, wslot = tree_inputs(self.emb, tokens, parents, positions, slots, seen, self.rows, self.cache_len)
        for r in range(self.rows):  # the scatter: every row writes, padding rows what the last real one does
            self.slots[int(wslot[r])] = (int(pos[r]), int(hidden[r, 0]))
        ids = self.rng.integers(100, 900, (1 + len(self.hit), self.rows, TOPK))
        for r in range(self.rows):
            sees = [self.slots[c] for c in np.nonzero(mask[r] == 0)[0]]
            assert sorted(p for p, _ in sees) == list(range(int(pos[r]) + 1)), "a row sees each position up to its own once"
            for k in range(1 + len(self.hit)):
                t = choice(sees)
                sees.append((int(pos[r]) + 1 + k, t))
                rank = 0 if k == 0 else int(np.searchsorted(np.cumsum(self.hit[k - 1]), self.rng.random()))
                if rank < TOPK:
                    ids[k, r, rank] = t
        return ids


def greedy(prompt, max_new):
    seq, out = list(enumerate(prompt)), []
    while len(out) < max_new and (not out or out[-1] != 1):
        out.append(choice(seq))
        seq.append((len(seq), out[-1]))
    return out


def main():
    rng = np.random.default_rng(3)
    head = [16, 700, 19]  # a template: every prompt starts with it
    prompts = [head + rng.integers(2, 900, rng.integers(1, 40)).tolist() for _ in range(40)]
    want = [greedy(p, 30) for p in prompts]
    for name, hit in (("no guess right", [[0.0] * 4] * 2), ("some", [[0.4, 0.1, 0.05, 0.03], [0.3, 0.1, 0.0, 0.0]]),
                      ("all right", [[1.0, 0, 0, 0]] * 2)):
        for tree in (DRAFT_TREE, []):
            m = Model(8, 96, hit, 5)
            d = TreeDecoder(m.step, 8, 96, tree)
            got = [d.generate(p, 30, {1}) for p in prompts]
            assert got == want, f"{name}: not greedy decoding's tokens"
            rate = sum(len(o) - 1 for o in got) / d.passes
            print(f"{name}, {len(tree)} drafts: {rate:.2f} tokens a pass, {d.reused} prompt tokens kept")
            assert d.reused >= len(head) * (len(prompts) - 1)
            if not tree or name == "no guess right":
                assert rate == 1.0
            elif name == "all right":
                assert rate > 2.5
    # three heads (export_q8b.py --draft-k 3): the tree with a third level
    d = TreeDecoder(Model(8, 96, [[1.0, 0, 0, 0]] * 3, 5).step, 8, 96)
    assert [d.generate(p, 30, {1}) for p in prompts] == want
    assert sum(len(w) - 1 for w in want) / d.passes > 3.0
    # the same prompt twice: all of it but the last token (whose row gives the first choice) is kept
    d = TreeDecoder(Model(8, 96, hit, 5).step, 8, 96)
    assert d.generate(prompts[0], 30, {1}) == d.generate(prompts[0], 30, {1}) and d.reused == len(prompts[0]) - 1
    # fewer rows left than the tree has nodes, and a head fewer than its depth
    assert draft_tree(np.array([[5, 6, 7, 8], [9, 10, 11, 12]]), 3) == ([5, 9, 6], [0, 1, 0])
    assert draft_tree(np.array([[5, 6, 7, 8]]), 7) == ([5, 6, 7, 8], [0, 0, 0, 0])
    assert draft_tree(np.array([[5, 6, 7, 8]]), 0) == ([], [])
    print("ok")


if __name__ == "__main__":
    main()
