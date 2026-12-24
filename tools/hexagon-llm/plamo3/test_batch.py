#!/usr/bin/env python3
"""run_q8b.py's batched decoding on the host, no board: generate_batch over a stand-in model must give every prompt the
tokens it gets alone, and batch_inputs must lay out the mask and cache writes as the --batch programs expect.

The stand-in is a cache of tokens by (slot group, position), as the programs' KV caches are: a row's next token is a hash of
what its own attention would see (its sequence's cached tokens before the pass, its own rows of the pass up to itself),
so a row that saw another sequence's or a stale slot would choose differently.

  python3 test_batch.py
"""

import os
import sys
import zlib

import numpy as np

HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, HERE)
sys.path.insert(0, os.path.join(HERE, "..", "common"))
from run_q8b import batch_inputs, batch_slot_inputs, generate_batch, shared_prefix, slot_mask  # noqa: E402


class Model:
    def __init__(self, rows, cache_len, span, vocab=40):
        self.rows, self.cache_len, self.span, self.vocab = rows, cache_len, span, vocab
        self.slots = {}  # cache slot -> token
        self.emb = np.arange(1000, dtype=np.float32)[:, None] * np.ones((1, 4), np.float32)

    def step(self, spec):
        assert 1 <= len(spec) <= self.rows
        hidden, pos, mask, wsel, wmask = batch_inputs(self.emb, spec, self.rows, self.cache_len, self.span)
        out = []
        for r, (s, t, p) in enumerate(spec):
            seen = [self.slots[c] for c in np.nonzero(mask[r, : self.cache_len] == 0)[0]]
            seen += [spec[r2][1] for r2 in np.nonzero(mask[r, self.cache_len:] == 0)[0]]
            assert hidden[r, 0] == t and pos[r] == p
            out.append(2 + zlib.crc32(np.array(seen, np.int64).tobytes()) % (self.vocab - 2))
        for c, r in zip(*np.nonzero(wsel)):  # the pass's cache writes
            assert wmask[c, 0] == 1.0
            self.slots[c] = spec[r][1]
        assert int(wmask.sum()) == len(spec)
        return np.array(out)


class SlotModel(Model):
    """the same over batch_slot_inputs (--scatter): the pass's tokens written first, then each row reads the slots it sees"""

    def __init__(self, rows, cache_len, span, shared):
        super().__init__(rows, cache_len, span)
        self.shared, self.at = shared, {}

    def step(self, spec):
        hidden, pos, mask, wslot = batch_slot_inputs(self.emb, spec, self.rows, self.cache_len, self.span, self.shared)
        for r in range(self.rows):
            self.slots[wslot[r]], self.at[wslot[r]] = int(hidden[r, 0]), pos[r]
        out = []
        for r in range(self.rows):
            cs = np.nonzero(mask[r] == 0)[0]
            assert [self.at[c] for c in cs] == list(range(pos[r] + 1))  # every earlier position once, in slot order
            out.append(2 + zlib.crc32(np.array([self.slots[c] for c in cs], np.int64).tobytes()) % (self.vocab - 2))
        assert out[len(spec):] == [out[len(spec) - 1]] * (self.rows - len(spec))
        return np.array(out[: len(spec)])


def test_shared():
    """the prompts' common start fed once: the same outputs as each prompt alone, fewer rows, slots reused"""
    rng = np.random.default_rng(4)
    head = list(rng.integers(2, 900, 7))
    prompts = [head + list(rng.integers(2, 900, rng.integers(1, 30))) for _ in range(23)]
    rows, C = 16, 2048
    assert shared_prefix(prompts, rows) == 7 and shared_prefix(prompts, 4) == 4 and shared_prefix(prompts[:1], rows) == 0
    assert shared_prefix([head, head], rows) == 6  # a token of its own left to feed
    alone = [generate_batch(Model(rows, C, C).step, [p], 1, rows, C, 30, {1})[0][0] for p in prompts]
    used = {}
    for shared in (0, 3, 7):
        for batch in (4, 16):
            m = SlotModel(rows, C, C // batch, shared)
            outs, _, used[shared, batch] = generate_batch(m.step, prompts, batch, rows, C // batch, 30, {1}, shared)
            assert outs == alone, (shared, batch)
    assert all(used[0, b] - used[7, b] == 7 * 22 for b in (4, 16)), used
    print("shared prompt start ok")


def main():
    rng = np.random.default_rng(3)
    prompts = [list(rng.integers(2, 900, rng.integers(3, 40))) for _ in range(11)]
    eos = {1}
    rows, cache_len = 16, 1024  # 128 slots a sequence at batch 8: every prompt (< 40) + 30 tokens fits
    alone = []
    for pr in prompts:
        m = Model(rows, cache_len, cache_len)
        o, _, _ = generate_batch(m.step, [pr], 1, rows, cache_len, 30, eos)
        alone += o
    for batch in (2, 4, 8):
        m = Model(rows, cache_len, cache_len // batch)
        outs, passes, used = generate_batch(m.step, prompts, batch, rows, cache_len // batch, 30, eos)
        assert outs == alone, f"batch {batch}: outputs differ from each prompt alone"
        print(f"batch {batch}: {passes} passes, {used / passes:.1f} rows a pass, outputs equal to each prompt alone")
    # a stand-in that cannot see the block's other sequences (the constant causal mask of a program exported without --batch)
    # would differ: check the mask keeps sequences apart
    spec = [(0, 5, 0), (0, 6, 1), (3, 7, 4), (3, 8, 5), (1, 9, 0)]
    _, _, mask, _, _ = batch_inputs(np.zeros((10, 1), np.float32), spec, 8, 64, 16)
    blk = mask[:, 64:] == 0
    assert blk[:5, :5].tolist() == [[1, 0, 0, 0, 0], [1, 1, 0, 0, 0], [0, 0, 1, 0, 0], [0, 0, 1, 1, 0], [0, 0, 0, 0, 1]]
    assert (mask[2, :64] == 0).nonzero()[0].tolist() == [48, 49, 50, 51]  # sequence 3's positions 0-3
    assert blk[5:, 5:].tolist() == np.eye(3, dtype=bool).tolist() and not mask[5:, :64].__eq__(0).any()
    # the same over the slots after the pass's writes (the default export): a row sees its sequence's slots up to its own
    _, _, mask, wsel, wmask = batch_inputs(np.zeros((10, 1), np.float32), spec, 8, 64, 16)
    sm = slot_mask(mask, wsel, wmask) == 0
    assert [sm[r].nonzero()[0].tolist() for r in range(5)] == [[0], [0, 1], [48, 49, 50, 51, 52], [48, 49, 50, 51, 52, 53], [16]]
    assert not sm[5:].any()  # padding rows: nothing (all -1e9, a uniform softmax whose output is dropped)
    print("mask layout ok")


if __name__ == "__main__":
    main()


def test_loop():
    """generate_loop against a stand-in --loop program whose next token is the input token + 1 (row 0 fed back on the
    device), with a stop token: the same tokens as one call per step"""
    import run_q8b as Q
    rows, C = 8, 64
    st = {}

    def call(tokens, positions, iters):
        if tokens is not None:
            st["t"], st["p"] = tokens.copy(), positions.copy()
        outs = []
        for _ in range(iters):
            nxt = st["t"] + 1
            outs.append(nxt.copy())
            st["t"] = st["t"].copy(); st["t"][0] = nxt[0]; st["p"] = st["p"].copy(); st["p"][0] += 1
        return np.array(outs)

    for steps in (1, 3, 8):
        out, _ = Q.generate_loop(call, list(range(10, 21)), rows, C, 12, steps, eos={27})
        assert out == list(range(21, 28)), (steps, out)
    print("loop generation ok")


if __name__ == "__main__":
    test_loop()


def test_scatter():
    """scatter_inputs (export_q8b.py --scatter): a cache written row by row at wslot, padding rows repeating the last real
    row, equals the wsel / wmask write (cache * (1 - wmask) + wsel @ rows) for single-sequence and batched blocks"""
    import run_q8b as Q
    from run_phone_spec import block_inputs
    rng = np.random.default_rng(5)
    rows, C = 8, 64
    emb = rng.standard_normal((50, 3)).astype(np.float32)
    cases = [block_inputs(emb[[4, 5, 6]], 10, rows, C), block_inputs(emb[list(range(8))], 0, rows, C),
             Q.batch_inputs(emb, [(0, 5, 0), (0, 6, 1), (3, 7, 4), (1, 9, 0)], rows, C, 16)]
    for hidden, pos, mask, wsel, wmask in cases:
        sm = Q.slot_mask(mask, wsel, wmask)
        h2, p2, m2, wslot = Q.scatter_inputs(hidden, pos, sm, wsel)
        n = int(wmask.sum())
        assert (h2[:n] == hidden[:n]).all() and (p2[:n] == pos[:n]).all() and (m2[:n] == sm[:n]).all()
        assert all((x[n:] == x[n - 1]).all() for x in (h2, p2, m2, wslot))
        cache = rng.standard_normal((C, 3)).astype(np.float32)
        vals = h2  # the keys a row computes: a function of its hidden state, position and mask
        want = cache * (1 - wmask) + wsel @ vals
        got = cache.copy()
        for r in range(rows):
            got[wslot[r]] = vals[r]
        assert (got == want).all()
    print("scatter inputs ok")


def test_nbits():
    """export_q8b.std_mm writes the int4 weights to the external data file as it makes them: the DequantizeLinear form and the
    MatMulNBits form (--nbits) both read back from it as q * s (MatMulNBits: [N, K / 128, 64] codes + 8, low nibble first)"""
    import tempfile

    import onnx
    from onnx import helper as oh
    from onnx import numpy_helper as onh

    import export_q8b as E
    import plamo3_onnx as P
    rng = np.random.default_rng(7)
    K, N = 256, 96
    q = rng.integers(-8, 8, (K, N)).astype(np.int8)
    s = rng.random((K // 128, N)).astype(np.float32)
    want = (q.reshape(K // 128, 128, N) * s[:, None, :]).reshape(K, N)
    for nbits in (False, True):
        with tempfile.TemporaryDirectory() as d:
            b = P._Builder()
            b.nbits, path = nbits, os.path.join(d, "m.onnx")
            b.ext = (open(path + ".data", "wb"), "m.onnx.data")
            E.std_mm(b, "x", "w0", q, s)
            E.std_mm(b, "x", "w1", q[:, : N // 2], s[:, : N // 2])  # a second tensor at the next aligned offset
            b.ext[0].close()
            g = oh.make_graph(b.nodes, "t", [], [], b.inits)
            onnx.save(oh.make_model(g), path)
            m = onnx.load(path)
            t = {x.name: onh.to_array(x) for x in m.graph.initializer}
            for name, n in (("w0", N), ("w1", N // 2)):
                if nbits:
                    codes = t[name + "_nbits"].reshape(n, K // 2)
                    u = np.stack([codes & 15, codes >> 4], axis=-1).reshape(n, K).astype(np.int16) - 8
                    sc = t[name + "_nbits_scales"].reshape(n, K // 128)
                    got = (u.reshape(n, K // 128, 128) * sc[:, :, None]).reshape(n, K).T
                else:
                    got = (t[name + "_q"].astype(np.float32).reshape(K // 128, 128, n) * t[name + "_s"][:, None, :]).reshape(K, n)
                assert (got == want[:, :n]).all(), (nbits, name)
            ops = [(x.op_type, x.domain) for x in m.graph.node]
            assert ops == ([("MatMulNBits", "com.microsoft")] * 2 if nbits else [("DequantizeLinear", ""), ("MatMul", "")] * 2), ops
    print("int4 weights in external data ok (DequantizeLinear and MatMulNBits)")


if __name__ == "__main__":
    test_shared()
    test_scatter()
    test_nbits()
