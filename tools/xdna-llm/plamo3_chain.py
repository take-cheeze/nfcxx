#!/usr/bin/env python3
"""PLaMo 3 Translate 2B on the XDNA2 NPU with the fused chain (chain_design.py): 25 launches a token.

  python plamo3_chain.py build BDIR
  TOKENIZER_PYTHON=... python plamo3_chain.py run CKPT QDIR BDIR --text "..." --target en [--check]
"""
import argparse, collections, heapq, json, math, os, sys, time
from pathlib import Path
import numpy as np

HERE = Path(__file__).parent
sys.path.insert(0, str(HERE))
sys.path.insert(0, str(HERE.parent / "hexagon-llm" / "common"))  # plamo3_reference, llm_reference
import chain_design as C
from plamo3_xdna import STOP, prompt, reference_logits, tokenizer_call


DRAFT_TEMP = 1.5  # the draft heads are overconfident: with this, expected = kept drafts on held-out translations


class ChainRows:
    """8-token GEMMs on the chain's xclbin (its rows_<shape> instruction streams).  An arena per stream and shape,
    its config written once: a pass stages x into xs[s][name] ([k/512][256][8][2] bf16 pairs), start(s, name, W)
    submits, result(s, name, run) waits -> raw [n/16, 8, 16].  With several streams, other passes' launches wait in
    the device's queue while the host works on one pass's."""

    def __init__(self, rt, bdir, streams=8, extra=()):
        import pyxrt
        self.rt, self.nt, self.dirs, self.extra = rt, C.NT, pyxrt.xclBOSyncDirection, tuple(extra)
        for s in C.SHAPES:
            rt.add_insts("rows_" + s, Path(bdir) / ("rows_" + s) / "insts.bin")
        self.ar, self.xs = [], []
        for _ in range(streams):
            ar = {}
            for name in C.SHAPES:
                b = rt.buf(0, C.ARENA * 4, np.float32)
                b.a[:] = 0
                b.a[C.A_CFG:C.A_CFG + C.CFGN].view(np.int32)[:] = C.cfg_words("rows_" + name)
                b.to_dev()
                ar[name] = b
            self.ar.append(ar)
            self.xs.append({k: b.a[C.A_X:C.A_Y].view(np.uint16) for k, b in ar.items()})

    def weight(self, q):
        w = C.pack_rows(q)
        b = self.rt.buf(1, w.size)
        b.a[:] = w
        b.to_dev()
        return b

    def start(self, s, name, W):
        ar = self.ar[s][name]
        ar.bo.sync(self.dirs.XCL_BO_SYNC_BO_TO_DEVICE, C.SHAPES[name][1] * self.nt * 2, C.A_X * 4)
        return self.rt.start("rows_" + name, ar, W, *self.extra)

    def result(self, s, name, run):
        import pyxrt
        st = run.wait(60000)
        if st != pyxrt.ert_cmd_state.ERT_CMD_STATE_COMPLETED:
            raise RuntimeError(f"rows_{name}: {st}")
        n, ar = C.SHAPES[name][0], self.ar[s][name]
        ar.bo.sync(self.dirs.XCL_BO_SYNC_BO_FROM_DEVICE, n * self.nt * 4, C.A_Y * 4)
        return ar.a[C.A_Y:C.A_Y + n * self.nt].reshape(n // C.ROWS, self.nt, C.ROWS)


TREE_ROWS = 8  # of a pass's 16: more drafts are rarely kept and cost attention on the host


class HostBuf:
    """a cache only the host reads and writes"""

    def __init__(self, n):
        raw = np.zeros(n * 4 + 64, np.uint8)
        o = -raw.ctypes.data % 64
        self.a = raw[o:o + n * 4].view(np.float32)


def rows_dir(bdir, rows):
    """where the fused kinds for `rows` rows a launch are"""
    return Path(bdir) if rows == 16 else Path(bdir) / f"rows{rows}"


class FusedRows:
    """rows_design.py's launches (an xclbin and hardware context of their own), with ChainRows' interface: an arena a
    stream; W is a launch's weight buffer.  result() -> (q/k/v or logits [groups][16][16], residual stream)"""

    def __init__(self, bdir, streams, rows=16):
        import pyxrt
        from rows_design import Layout
        D, bdir = Layout(rows), rows_dir(bdir, rows)
        from xdna_rt import Runner
        self.D, self.nt, self.dirs = D, D.NT, pyxrt.xclBOSyncDirection
        self.rt = Runner(Path(bdir) / "rmid" / "final.xclbin")
        for k in D.KINDS:
            self.rt.add_insts(k, Path(bdir) / k / "insts.bin")
        self.ar = [self.rt.buf(0, D.ARENA * 4, np.float32) for _ in range(streams)]
        for b in self.ar:
            b.a[:] = 0
            b.to_dev()

    def weight(self, kind, gains, mats):
        b = self.rt.buf(1, self.D.HEADB + self.D.wbytes(*self.D.KINDS[kind]))
        b.a[:self.D.HEADB] = self.D.pack_head(kind, gains)
        b.a[self.D.HEADB:] = np.concatenate(mats, 1).reshape(-1)
        b.to_dev()
        return b

    def start(self, s, name, W):
        D, b = self.D, self.ar[s]
        off, n = (D.A_H, C.HID * D.NT) if name == "rfirst" else (D.A_XO, C.ATTN * D.NT // 2)
        b.bo.sync(self.dirs.XCL_BO_SYNC_BO_TO_DEVICE, n * 4, off * 4)
        return self.rt.start(name, b, W)

    def result(self, s, name, run):
        import pyxrt
        st = run.wait(60000)
        if st != pyxrt.ert_cmd_state.ERT_CMD_STATE_COMPLETED:
            raise RuntimeError(f"{name}: {st}")
        D, b = self.D, self.ar[s]
        n = (C.VOCAB if name == "rlast" else C.QKV) * D.NT
        b.bo.sync(self.dirs.XCL_BO_SYNC_BO_FROM_DEVICE, n * 4, D.A_Y * 4)
        if name == "rlast":
            b.bo.sync(self.dirs.XCL_BO_SYNC_BO_FROM_DEVICE, C.HID * D.NT * 4, D.A_H * 4)
        return b.a[D.A_Y:D.A_Y + n]


class ChainModel:
    def __init__(self, ckpt, qdir, bdir, streams=8, npu_attn=True, chain=True, rows=16):
        """chain=False: only the fused multi-row launches (rows_design.py; prompt and draft-tree passes, no step()):
        one hardware context and one copy of the weights; rows: a fused launch's"""
        import plamo3_reference as R
        import pyxrt
        from xdna_rt import Runner
        self.pyxrt = pyxrt
        self.R = r = R.Plamo3Reference.from_checkpoint(ckpt)
        self.rt = rt = Runner(Path(bdir) / "mid" / "final.xclbin") if chain else None
        self.patch = {}
        for k in C.KINDS if chain else ():
            rt.add_insts(k, Path(bdir) / k / "insts.bin")
            if k in C.PATCHED:
                self.patch[k] = (dict(np.load(Path(bdir) / k / "patch.npz")),
                                 np.fromfile(Path(bdir) / k / "insts.bin", np.uint32))
        self.npu_attn = npu_attn
        t = time.time()
        Z = [np.load(Path(qdir) / f"{i:02d}.npz") for i in range(r.L)]
        zh = np.load(Path(qdir) / "head.npz")
        if chain:
            self._chain_weights(Z, zh)
        # the KV cache of every layer (the NPU's blocked layout; prompt passes write it on the host) and the
        # per-token buffer (each decode kind's config piece, attention header and rope table)
        self.cache = [rt.buf(2, C.CACHE * 4, np.float32) if chain else HostBuf(C.CACHE) for _ in range(r.L)]
        if chain:
            self.tok = rt.buf(3, C.TOKW * 4, np.float32)
            self.tok.a[:] = 0
            for k in C.KINDS:
                self.tok.a[C.TOKK[k] * C.PIECE:][:C.CFGN].view(np.int32)[:] = C.cfg_words(k)
            self.tok.to_dev()
        self.pre = None
        self.fused = (rows_dir(bdir, rows) / "rmid").exists()
        if self.fused:
            self.pre = FusedRows(bdir, streams, rows)
            R = self.pre.nt
            self.st = [dict(qkv=np.zeros((R, C.QKV), np.float32), att=np.zeros((R, C.ATTN), np.uint16),
                            zero=np.zeros(R, np.float32)) for _ in range(streams)]
        elif (Path(bdir) / "rows_qkv").exists():  # multi-row passes on the chain's own xclbin
            self.pre = ChainRows(rt, bdir, streams, extra=(self.cache[0], self.tok))
            self.pw = [{m: (self.pre.weight(z[m + "_q"]), z[m + "_s"].reshape(-1).astype(np.float32))
                        for m in ("qkv", "o", "gu", "d")} for z in Z]
            hn = C.SHAPES["head"][0]  # the LM head in C.HEAD_PARTS launches (for verify passes)
            self.phead = [(self.pre.weight(zh["q"][j:j + hn]), zh["s"].reshape(-1)[j:j + hn].astype(np.float32))
                          for j in range(0, C.VOCAB, hn)]
            R = self.pre.nt
            self.st = [dict(h=np.zeros((R, C.HID), np.float32), qkv=np.zeros((R, C.QKV), np.float32),
                            att=np.zeros((R, C.ATTN), np.uint16), fold=np.zeros(R, np.float32),
                            fold2=np.zeros(R, np.float32)) for _ in range(streams)]
        print(f"weights packed in {time.time() - t:.1f} s", flush=True)
        g = lambda name: r.w(name).astype(np.float32)
        p = lambda i, n: g(f"model.layers.layers.{i}.{n}.weight")
        self.gains = {}
        for i in range(r.L):
            nxt = (1.0 + p(i + 1, "pre_mixer_norm")) if i + 1 < r.L else (1.0 + g("model.norm.weight"))
            self.gains[i] = (0.2 + p(i, "post_mixer_norm"), 1.0 + p(i, "pre_mlp_norm"),
                             1.0 / 5 ** 1.5 + p(i, "post_mlp_norm"), nxt)
        self.g0 = 1.0 + p(0, "pre_mixer_norm")
        if self.fused:
            self.fw = self._fused_weights(Z, zh)
        self.qn1 = [1.0 + p(i, "mixer.q_norm") for i in range(r.L)]
        self.kn1 = [1.0 + p(i, "mixer.k_norm") for i in range(r.L)]
        self.full = [(i + 1) % r.pattern == 0 for i in range(r.L)]
        if chain:
            self._blocks()
        self.ops = _hostops()
        self.scale = np.float32(1.0 / math.sqrt(r.hd))
        self.embed = r.src.f32("model.embed_tokens.weight")
        r._cache.clear()
        self.chain = chain
        self.pos, self.qdir, self.med_w, self.hid = 0, qdir, [], None
        self.host_dirty = None  # cache positions [lo, hi) the host wrote since the device last saw them
        self.dev_dirty = None   # ... and the device wrote since the host last read them
        self.t_npu = 0.0
        self.launches = 0

    def _blocks(self):
        r, rt, pyxrt = self.R, self.rt, self.pyxrt
        # the decode blocks: launch k (0 = first, k = layer k-1) reads block k and writes block k+1; gains and the
        # attention records' q/k norm gains are written once
        nblk = r.L + 2
        self.big = pyxrt.bo(rt.device, nblk * C.BLOCK, pyxrt.bo.host_only, rt.kernel.group_id(3))
        self.blk = np.frombuffer(self.big.map(), np.float32).reshape(nblk, C.BLOCKW)
        self.blk[:] = 0
        self.blk[0, C.A_GNEXT:C.A_GNEXT + C.HID] = self.g0
        for i in range(r.L):
            b = self.blk[i + 1]
            for off, gain in zip((C.A_GPM, C.A_GPRE, C.A_GPOST, C.A_GNEXT), self.gains[i]):
                b[off:off + C.HID] = gain
            for j in range(C.NKV):
                rec = C.A_QKV + j * C.BJ + (C.NQH + 2) * C.HD  # after q, k, v
                b[rec:rec + C.HD] = self.qn1[i]
                b[rec + C.HD:rec + 2 * C.HD] = self.kn1[i]
        self.big.sync(pyxrt.xclBOSyncDirection.XCL_BO_SYNC_BO_TO_DEVICE)

        class View:
            def __init__(self, bo):
                self.bo = bo
        self.views = [View(pyxrt.bo(self.big, 2 * C.BLOCK, k * C.BLOCK)) for k in range(r.L + 1)]
        self.kinds = ["first"] + ["last" if i == r.L - 1 else "midf" if self.full[i] else "mid" for i in range(r.L)]

    def _chain_weights(self, Z, zh):
        qo = C.qkv_order()  # the chain's q/k/v come out regrouped per KV head (the attention cores' records)
        qkv = [C.pack_matrix(z["qkv_q"], z["qkv_s"].reshape(-1), qo) for z in Z]
        order = C.gu_order()

        def bo(mats):
            flat = C.pack_launch(mats)
            b = self.rt.buf(1, flat.size)
            b.a[:] = flat
            b.to_dev()
            return b

        self.wts = [bo([qkv[0]])]  # launch k's weights: the first, then layer k-1's
        for i in range(self.R.L):
            z = Z[i]
            last = qkv[i + 1] if i + 1 < self.R.L else C.pack_matrix(zh["q"], zh["s"].reshape(-1))
            self.wts.append(bo([C.pack_matrix(z["o_q"], z["o_s"].reshape(-1)),
                                C.pack_matrix(z["gu_q"], z["gu_s"].reshape(-1), order),
                                C.pack_matrix(z["d_q"], z["d_s"].reshape(-1)), last]))

    def _fused_weights(self, Z, zh):
        D, L, zero = self.pre.D, self.R.L, np.zeros(C.HID, np.float32)
        m = lambda i, k, *o: D.pack(Z[i][k + "_q"], Z[i][k + "_s"].reshape(-1), *o)
        out = [self.pre.weight("rfirst", (zero, zero, zero, self.g0), [m(0, "qkv")])]
        for i in range(L):
            hq, hs, hn = zh["q"], zh["s"].reshape(-1), C.VOCAB // D.HEAD_PARTS
            nxt = [m(i + 1, "qkv")] if i + 1 < L else [D.pack(hq[j:j + hn], hs[j:j + hn]) for j in range(0, C.VOCAB, hn)]
            out.append(self.pre.weight("rmid" if i + 1 < L else "rlast", self.gains[i],
                                       [m(i, "o"), *[m(i, "gu", D.gu_order(j)) for j in range(D.GU_PARTS)], m(i, "d")] + nxt))
        return out

    def _pass_fused(self, s, toks, pos, logits, tree=None, segs=None):
        """_pass with rows_design.py's launches: the host only does the attention between them.  segs: the rows are of
        several texts, [(caches, a, b, pos)]: rows a .. b-1 are positions pos.. of the text with these caches"""
        r, o, st, D, a, n = self.R, self.ops, self.st[s], self.pre.D, self.pre.ar[s].a, len(toks)
        P = lambda x: x.ctypes.data
        one = np.ones(max(C.QKV, C.VOCAB), np.float32)
        h = np.zeros((D.NT, C.HID), np.float32)
        h[:n] = self.embed[toks]
        a[D.A_H:D.A_H + h.size] = h.reshape(D.NT, -1, C.ROWS).transpose(1, 0, 2).reshape(-1)
        at = [q + j for _, x, y, q in segs for j in range(y - x)] if segs else [
            pos + (int(tree[1][j]) if tree else j) for j in range(n)]
        tabs = [self._rope_cs(q) for q in at]
        cs = [np.stack([t[k] for t in tabs]) for k in (0, 1)]
        if segs:
            sa = np.array([x for _, x, _, _ in segs] + [n], np.int32)
            sp = np.array([q for *_, q in segs], np.int32)
        raw = yield "rfirst", self.fw[0]
        for i in range(r.L):
            o.finish_rows(P(raw), C.QKV, D.NT, n, P(st["zero"]), P(one), P(st["qkv"]), C.QKV)
            if segs is None:
                self._attn(i, P(st["qkv"]), pos, n, cs, P(st["att"]), tree)
            else:
                full = (i + 1) % r.pattern == 0
                kv = np.array([v[i].a.ctypes.data for v, *_ in segs], np.uintp)
                rc = o.attn_texts(len(segs), P(sa), P(sp), P(kv), P(st["qkv"]), r.nh, r.nkv, r.hd,
                                  0 if full or r.window is None else r.window, P(cs[1 if full else 0]), P(self.qn1[i]),
                                  P(self.kn1[i]), C.NB, float(self.scale), P(st["att"]))
                assert rc == 0, "hostops.c: unsupported attention shape"
            o.stage_blk(P(st["att"]), n, D.NT, C.ATTN, P(a) + D.A_XO * 4)
            if i + 1 == r.L and not logits:  # the last layer's keys and values are in: nothing else is needed
                return None
            raw = yield ("rmid" if i + 1 < r.L else "rlast"), self.fw[i + 1]
        self.hid = a[D.A_H:D.A_H + h.size].reshape(-1, D.NT, C.ROWS).transpose(1, 0, 2).reshape(D.NT, -1)[:n].copy()
        out = np.empty((n, C.VOCAB), np.float32)
        o.finish_rows(P(raw), C.VOCAB, D.NT, n, P(st["zero"]), P(one), P(out), C.VOCAB)
        return out

    def _sync(self, buf, off, n, to_dev):
        d = self.pyxrt.xclBOSyncDirection
        buf.bo.sync(d.XCL_BO_SYNC_BO_TO_DEVICE if to_dev else d.XCL_BO_SYNC_BO_FROM_DEVICE, n * 4, off * 4)

    def _cache_sync(self, rng, to_dev):
        """the cache blocks of positions [lo, hi) of every layer and KV head, to or from the device"""
        lo, hi = rng[0] // C.KB, (rng[1] - 1) // C.KB + 1
        for c in self.cache:
            for h in range(C.NKV):
                self._sync(c, (h * C.NB + lo) * C.KVB, (hi - lo) * C.KVB, to_dev)

    @staticmethod
    def _grow(rng, lo, hi):
        return (lo, hi) if rng is None else (min(rng[0], lo), max(rng[1], hi))

    def _rope_cs(self, pos):
        """[local, full]: cos then the signed sin, so that x*cos + roll(x, 64)*sin == the reference's rotate_half"""
        r = self.R
        out = []
        for full in (False, True):
            f = pos * (r.inv_full if full else r.inv_local)
            conc = r.conc if full else 1.0
            c, sn = np.cos(f) * conc, np.sin(f) * conc
            out.append(np.concatenate([c, c, -sn, sn]).astype(np.float32))
        return out

    def _attn(self, i, qkv, pos0, rows, cs, out, tree=None):
        """layer i's attention of positions pos0 .. pos0+rows-1 (hostops.c): qkv [rows][4096] (address) -> k/v into
        the cache, bf16 [rows][3072] into out; cs: (local, full) rope tables, [rows][256] each; tree: the rows'
        (visibility bits, depths) if they are a draft tree"""
        r = self.R
        full = (i + 1) % r.pattern == 0
        window = 0 if full or r.window is None else r.window
        if self.dev_dirty is not None:  # the device's k/v writes, before the host reads the cache
            self._cache_sync(self.dev_dirty, False)
            self.dev_dirty = None
        rc = self.ops.attn_rows(qkv, rows, r.nh, r.nkv, r.hd, pos0, window, cs[1 if full else 0].ctypes.data,
                                self.qn1[i].ctypes.data, self.kn1[i].ctypes.data, self.cache[i].a.ctypes.data,
                                C.NB, float(self.scale), out, *([x.ctypes.data for x in tree] if tree else (None, None)))
        assert rc == 0, "hostops.c: unsupported attention shape"
        self.host_dirty = self._grow(self.host_dirty, pos0, pos0 + rows)

    def load_medusa(self, path):
        """two Medusa draft heads (npu-zenpu/plamo3/medusa_train.py; W [K][blocks][H][H], y = y + silu(y W^T + b) a
        block, from the final norm's output) and the LM head's rows of the npz's `vocab` (the tokens drafts come from,
        see the `shortlist` command; all tokens without it), int4, for hostops.c's draft()"""
        z = np.load(path)
        W, b = z["W"][:2], z["b"][:2].astype(np.float32)
        if W.ndim == 3:
            W, b = W[:, None], b[:, None]

        def nib(q):  # [n, H] codes -> 64 B: elements 0..63 low, 64..127 high
            u = (q + 8).astype(np.uint8).reshape(len(q), -1, 2, 64)
            return np.ascontiguousarray((u[:, :, 0] | (u[:, :, 1] << 4)).reshape(len(q), -1))
        self.med_w = []
        for j in range(W.shape[1]):
            w = W[:, j].reshape(2 * C.HID, C.HID)
            s = np.abs(w).max(1) / 7.0
            s[s == 0] = 1.0
            q = np.clip(np.round(w / s[:, None]), -8, 7).astype(np.int8)
            self.med_w.append((nib(q), s.astype(np.float32), np.ascontiguousarray(b[:, j]).reshape(-1)))
        zh = np.load(Path(self.qdir) / "head.npz")
        self.med_ids = z["vocab"].astype(np.int64) if "vocab" in z else np.arange(C.VOCAB)
        self.med_lm = nib(zh["q"][self.med_ids]), zh["s"].reshape(-1)[self.med_ids].astype(np.float32)

    def draft(self, h, rows, top=6):
        """a draft tree after the token chosen from hidden state h (before the final norm): the at most rows - 1
        likeliest nodes by the product of the heads' probabilities.  (tokens, parents (rows; 0 = the chosen token),
        the expected number of them that will be kept)"""
        import ctypes
        hn = (h / np.sqrt(np.mean(h * h) + 1e-6) * self.gains[self.R.L - 1][3]).astype(np.float32)
        ptrs = [(ctypes.c_void_p * len(self.med_w))(*[m[k].ctypes.data for m in self.med_w]) for k in range(3)]
        ids, pr = np.empty((2, top), np.int32), np.empty((2, top), np.float32)
        self.ops.draft(hn.ctypes.data, len(self.med_w), *ptrs, *[x.ctypes.data for x in self.med_lm], len(self.med_ids),
                       DRAFT_TEMP, top, ids.ctypes.data, pr.ctypes.data)
        ids = self.med_ids[ids]
        heap = [(-float(pr[0, i]), 0, 0, int(ids[0, i])) for i in range(top)]  # (-prob, depth, parent row, token)
        heapq.heapify(heap)
        toks, parents, gain = [], [], 0.0
        while heap and len(toks) < rows - 1:
            q, d, par, t = heapq.heappop(heap)
            toks.append(t)
            parents.append(par)
            gain -= q
            if d == 0:
                for i in range(top):
                    heapq.heappush(heap, (q * float(pr[1, i]), 1, len(toks), int(ids[1, i])))
        return toks, parents, gain

    def _pass(self, s, toks, pos, logits, tree=None):
        """one multi-row pass of up to R tokens at positions pos.. on stream s, as a generator: it stages a launch's
        input, yields (name, W) and is sent the raw output.  Writes the KV caches; returns the logits of every row
        [len(toks), vocab] with logits, else None.  tree: the rows are a draft tree, (visibility bits, depths).
        With logits, self.hid is the rows' final hidden states (before the final norm)."""
        if self.fused:
            return (yield from self._pass_fused(s, toks, pos, logits, tree))
        r, R, o, st, xs = self.R, self.pre.nt, self.ops, self.st[s], self.pre.xs[s]
        n = len(toks)
        assert 0 < n <= R <= 16
        P = lambda x: x.ctypes.data
        fold, fold2, h, qkv, att = P(st["fold"]), P(st["fold2"]), st["h"], P(st["qkv"]), P(st["att"])
        Xq, Xo, Xg, Xd, Xh = (P(xs[k]) for k in ("qkv", "o", "gu", "d", "head"))
        h[:] = 0
        h[:n] = self.embed[toks]
        tabs = [self._rope_cs(pos + (int(tree[1][j]) if tree else j)) for j in range(n)]
        cs = [np.stack([t[k] for t in tabs]) for k in (0, 1)]
        for i in range(r.L):
            w = self.pw[i]
            gpm, gpre, gpost, _ = self.gains[i]
            gin = self.g0 if i == 0 else self.gains[i - 1][3]
            o.stage_rows(P(h), n, R, C.HID, P(gin), Xq, fold)
            raw = yield "qkv", w["qkv"][0]
            o.finish_rows(P(raw), C.QKV, R, n, fold, P(w["qkv"][1]), qkv, C.QKV)
            self._attn(i, qkv, pos, n, cs, att, tree)
            o.stage_bf16(att, n, R, C.ATTN, Xo, fold)
            raw = yield "o", w["o"][0]
            o.finish_res(P(raw), C.HID, R, n, fold, P(w["o"][1]), P(gpm), P(h))
            o.stage_rows(P(h), n, R, C.HID, P(gpre), Xg, fold)
            raw = yield "gu", w["gu"][0]
            o.finish_swiglu(P(raw), 2 * C.INTER, R, n, fold, P(w["gu"][1]), Xd, fold2)
            raw = yield "d", w["d"][0]
            o.finish_res(P(raw), C.HID, R, n, fold2, P(w["d"][1]), P(gpost), P(h))
        if not logits:
            return None
        self.hid = h[:n].copy()
        return (yield from self._head(s, h, n, self.gains[r.L - 1][3]))

    def _head(self, s, x, n, gain):
        """the LM head on rows x [n][HID] (normed with gain first, if given): [n, vocab]"""
        P, R, fold = lambda v: v.ctypes.data, self.pre.nt, self.st[s]["fold"]
        self.ops.stage_rows(P(x), n, R, C.HID, None if gain is None else P(gain), P(self.pre.xs[s]["head"]), P(fold))
        hn = self.phead[0][1].size
        out = np.empty((n, hn * len(self.phead)), np.float32)
        for j, (W, sc) in enumerate(self.phead):
            raw = yield "head", W
            self.ops.finish_rows(P(raw), hn, R, n, P(fold), P(sc), P(out) + j * hn * 4, out.shape[1])
        return out

    def _drive(self, gen):
        """a pass generator alone, launch by launch; its return value"""
        try:
            name, W = next(gen)
            while True:
                t = time.perf_counter()
                raw = self.pre.result(0, name, self.pre.start(0, name, W))
                self.t_npu += time.perf_counter() - t
                self.launches += 1
                name, W = gen.send(raw)
        except StopIteration as fin:
            return fin.value

    def tree_step(self, toks, parents):
        """a pass of a draft tree: row 0 is the next token toks[0], row j >= 1 the draft toks[j] after row
        parents[j - 1] (< j).  Keeps the path the greedy choices confirm.  Returns (its drafts, the logits after each
        of its rows); self.hid: the hidden state of its last row."""
        p0, vis, depth = self.pos, np.ones(len(toks), np.uint32), np.zeros(len(toks), np.int32)
        for j, q in enumerate(parents, 1):
            vis[j] = vis[q] | 1 << j
            depth[j] = depth[q] + 1
        L = self._drive(self._pass(0, toks, p0, True, tree=(vis, depth)))
        path = [0]
        while True:
            g = int(L[path[-1]].argmax())
            c = [j for j, q in enumerate(parents, 1) if q == path[-1] and toks[j] == g]
            if not c:
                break
            path.append(c[0])
        for d, r in enumerate(path):
            if d != r:
                for c in self.cache:
                    self.ops.move_kv(c.a.ctypes.data, C.NB, C.NKV, p0 + r, p0 + d)
        self.pos = p0 + len(path)
        self.hid = self.hid[path[-1]:path[-1] + 1]
        return [toks[r] for r in path[1:]], [L[r] for r in path]

    def passes(self, toks, logits_last=False):
        """toks through multi-row passes of R tokens, the streams' passes interleaved launch by launch: while the
        device runs one pass's launch, the host finishes another's and queues its next.  Pass k+1's layer-i
        attention reads pass k's layer-i keys and values: passes keep their order at every launch.  KV caches and
        the position advance by len(toks); with logits_last, returns the last pass's logits [rows, vocab]."""
        R, S = self.pre.nt, len(self.pre.ar)
        chunks = [toks[a:a + R] for a in range(0, len(toks), R)]
        live, ret = [], None  # [stream, generator, (name, run)], oldest pass first

        def begin(s):
            k = begin.next
            begin.next += 1
            gen = self._pass(s, chunks[k], self.pos, logits_last and k == len(chunks) - 1)
            self.pos += len(chunks[k])
            name, W = next(gen)
            live.append([s, gen, (name, self.pre.start(s, name, W))])
        begin.next = 0
        for s in range(min(S, len(chunks))):
            begin(s)
        while live:
            for e in list(live):  # a newer pass is always behind the older ones: its attention sees their keys
                s, gen, (name, run) = e
                t = time.perf_counter()
                raw = self.pre.result(s, name, run)
                self.t_npu += time.perf_counter() - t
                self.launches += 1
                try:
                    name, W = gen.send(raw)
                    e[2] = (name, self.pre.start(s, name, W))
                except StopIteration as fin:
                    ret = fin.value
                    live.remove(e)
                    if begin.next < len(chunks):
                        begin(s)
        return ret

    def rows(self, toks, logits=False):
        """up to R tokens at positions pos.. through all layers in one multi-row pass; KV caches and the position
        advance by len(toks).  With logits, returns the next-token logits of every row [len(toks), vocab]."""
        assert len(toks) <= self.pre.nt
        return self.passes(toks, logits)

    def prefill(self, toks):
        """Prompt tokens through multi-row passes (no logits): KV caches and positions advance."""
        self.passes(toks)

    def step(self, tok):
        """one token through the decode chain: the next-token logits.  With attention on the NPU, all 25 launches
        queue up front (the instruction streams patched for this position); else the host's attention between them."""
        if self.npu_attn and 1 <= self.pos < C.MAXLEN:
            return self._step_npu(tok)
        return self._step_host(tok)

    def _step_npu(self, tok):
        r, p, D = self.R, self.pos, self.pyxrt.xclBOSyncDirection
        if self.host_dirty is not None:  # prompt passes' k/v, before the device reads them
            self._cache_sync(self.host_dirty, True)
            self.host_dirty = None
        cs = self._rope_cs(p)
        tw = self.tok.a
        for k, window, full in (("mid", r.window, False), ("midf", None, True), ("last", None, True)):
            kvp, (t0, t1) = C.kv_params(p, window)
            base = C.TOKK[k] * C.PIECE
            tw[base + C.CFG_NOBJ:base + C.CFG_NOBJ + 1].view(np.int32)[0] = kvp[1]
            tw[base + 32:base + 34].view(np.int32)[:] = (t0, t1)
            tw[base + 64:base + 64 + 2 * C.HD] = cs[1 if full else 0]
            pt, words = self.patch[k]
            C.patch_insts(words, pt, kvp)
            bo, n = self.rt.insts[k]
            bo.write(words.tobytes(), 0)
            bo.sync(D.XCL_BO_SYNC_BO_TO_DEVICE)
        self.tok.to_dev()
        self.blk[0, C.A_H:C.A_H + C.HID] = self.embed[tok]
        self.big.sync(D.XCL_BO_SYNC_BO_TO_DEVICE, C.HID * 4, C.A_H * 4)
        t = time.perf_counter()
        runs = [self.rt.start(self.kinds[k], self.views[k], self.wts[k], self.cache[max(k - 1, 0)], self.tok)
                for k in range(r.L + 1)]
        for k, run in enumerate(runs):
            st = run.wait(60000)
            if st != self.pyxrt.ert_cmd_state.ERT_CMD_STATE_COMPLETED:
                raise RuntimeError(f"launch {k} ({self.kinds[k]}): {st}")
        self.t_npu += time.perf_counter() - t
        self.launches += len(runs)
        self.dev_dirty = self._grow(self.dev_dirty, p, p + 1)
        self.pos += 1
        last = r.L + 1
        self.big.sync(D.XCL_BO_SYNC_BO_FROM_DEVICE, C.VOCAB * 4, last * C.BLOCK + C.A_LAST * 4)
        return self._result(last)

    def _result(self, last):
        """the last launch's logits; its final hidden state goes to self.hid for the draft heads"""
        if self.med_w:
            self.big.sync(self.pyxrt.xclBOSyncDirection.XCL_BO_SYNC_BO_FROM_DEVICE, C.HID * 4,
                          last * C.BLOCK + C.A_H * 4)
            self.hid = self.blk[last, C.A_H:C.A_H + C.HID][None].copy()
        return self.blk[last, C.A_LAST:C.A_LAST + C.VOCAB].copy()

    def _qkv(self, k):
        """block k's q/k/v (written by launch k-1, regrouped per KV head) in the reference's order"""
        D = self.pyxrt.xclBOSyncDirection
        self.big.sync(D.XCL_BO_SYNC_BO_FROM_DEVICE, C.NKV * C.BJ * 4, k * C.BLOCK + C.A_QKV * 4)
        rec = self.blk[k, C.A_QKV:C.A_QKV + C.NKV * C.BJ].reshape(C.NKV, C.BJ)
        q = rec[:, :C.NQH * C.HD].reshape(-1)
        kk = rec[:, C.NQH * C.HD:(C.NQH + 1) * C.HD].reshape(-1)
        v = rec[:, (C.NQH + 1) * C.HD:(C.NQH + 2) * C.HD].reshape(-1)
        return np.concatenate([q, kk, v])

    def _step_host(self, tok):
        """the decode chain with the host's attention between launches (kinds midh, lasth)"""
        r, D = self.R, self.pyxrt.xclBOSyncDirection
        self.blk[0, C.A_H:C.A_H + C.HID] = self.embed[tok]
        self.big.sync(D.XCL_BO_SYNC_BO_TO_DEVICE, C.HID * 4, C.A_H * 4)
        cs = [c[None] for c in self._rope_cs(self.pos)]
        t = time.perf_counter()
        self.rt.run("first", self.views[0], self.wts[0], self.cache[0], self.tok)
        for i in range(r.L):
            k = i + 1
            qkv = self._qkv(k)
            att = self.blk[k, C.A_ATT:C.A_ATT + C.ATTN // 2].view(np.uint16)
            self._attn(i, qkv.ctypes.data, self.pos, 1, cs, att.ctypes.data)
            self.big.sync(D.XCL_BO_SYNC_BO_TO_DEVICE, C.ATTN * 2, k * C.BLOCK + C.A_ATT * 4)
            self.rt.run("lasth" if i == r.L - 1 else "midh", self.views[k], self.wts[k], self.cache[i], self.tok)
        self.t_npu += time.perf_counter() - t
        self.launches += r.L + 1
        self.pos += 1
        last = r.L + 1
        self.big.sync(D.XCL_BO_SYNC_BO_FROM_DEVICE, C.VOCAB * 4, last * C.BLOCK + C.A_LAST * 4)
        return self._result(last)


def _hostops():
    """hostops.c, built on first use (gcc) next to the source"""
    import ctypes, subprocess
    src, so = HERE / "hostops.c", HERE / "hostops.so"
    if not so.exists() or so.stat().st_mtime < src.stat().st_mtime:
        subprocess.run(["gcc", "-O3", "-march=native", "-fassociative-math", "-fno-signed-zeros", "-fno-trapping-math",
                        "-fopenmp", "-shared", "-fPIC", "-o", str(so), str(src), "-lm"], check=True)
    lib = ctypes.CDLL(str(so))
    P, I, F = ctypes.c_void_p, ctypes.c_int, ctypes.c_float
    sig = {"attn_rows": ([P, I, I, I, I, I, I, P, P, P, P, I, F, P, P, P], I),
           "attn_texts": ([I, P, P, P, P, I, I, I, I, P, P, P, I, F, P], I),
           "stage_blk": ([P, I, I, I, P], None),
           "draft": ([P, I, P, P, P, P, P, I, F, I, P, P], None),
           "move_kv": ([P, I, I, I, I], None),
           "stage_rows": ([P, I, I, I, P, P, P], None),
           "stage_bf16": ([P, I, I, I, P, P], None),
           "finish_rows": ([P, I, I, I, P, P, P, I], None),
           "finish_res": ([P, I, I, I, P, P, P, P], None),
           "finish_swiglu": ([P, I, I, I, P, P, P, P], None),
           "hostops_threads": ([I], None)}
    for name, (args, res) in sig.items():
        f = getattr(lib, name)
        f.argtypes, f.restype = args, res
    return lib


def lookup(ctx, n_draft, nmax=3, nmin=2):
    """prompt lookup: the tokens that followed the latest earlier occurrence of the context's last n-gram (n from
    nmax down to nmin) in the prompt and the output so far"""
    for n in range(nmax, nmin - 1, -1):
        if len(ctx) <= n:
            continue
        key = ctx[-n:]
        for s in range(len(ctx) - n - 1, -1, -1):
            if ctx[s:s + n] == key:
                d = ctx[s + n:s + n + n_draft]
                if d:
                    return d
    return []


def start(m, ids):
    """the prompt from position 0: returns the logits after its last token"""
    m.pos = 0
    if m.pre is None:
        for tok in ids[:-1]:
            m.step(tok)
        return m.step(ids[-1])
    # multi-row passes; the last one also yields the last token's logits (the LM head in 6 launches, ~3 ms) rather
    # than a chain step for it (all 1.32 GB of weights again)
    return m.passes(ids, logits_last=True)[-1]


def decode_tree(m, lg, max_new, on_logits=None, gate=None):
    """greedy decoding with the draft heads (load_medusa): after each token, a multi-row pass of a draft tree if it is
    expected to keep enough drafts, else a chain step.  Enough: (tree - step) / (time per token), from the times
    measured so far.  Without gate (the default without the chain) every pass is a tree.  The same tokens as decode() up to near ties.  (tokens, passes, trees among them)"""
    gate = m.chain if gate is None else gate
    out, passes, trees = [], 0, 0
    lgs, kept = [lg], []
    t_step, t_tree, t_tok = None, None, None
    ema = lambda a, x: x if a is None else 0.8 * a + 0.2 * x
    t0 = time.perf_counter()
    while True:
        for d, l in enumerate(lgs):  # the kept drafts, then the choice after the last of them
            if on_logits:
                on_logits(l)
            t = kept[d] if d < len(kept) else int(np.argmax(l))
            out.append(t)
            if t in STOP or len(out) >= max_new:
                return out, passes, trees
        d, parents, gain = m.draft(m.hid[-1], min(TREE_ROWS, m.pre.nt, C.MAXLEN - m.pos))
        need = 0.6 if t_step is None or t_tree is None else (t_tree - t_step) / t_tok
        tree = not m.chain or len(d) > 0 and (gain > need or not gate)
        if tree:
            kept, lgs = m.tree_step([out[-1]] + d, parents)
        else:
            kept, lgs = [], [m.step(out[-1])]
        t1 = time.perf_counter()
        dt, t0 = t1 - t0, t1
        t_tok = dt / len(lgs) if t_tok is None else 0.9 * t_tok + 0.1 * dt / len(lgs)
        if tree:
            t_tree = ema(t_tree, dt)
        else:
            t_step = ema(t_step, dt)
        passes += 1
        trees += tree


def decode(m, ids, lg, max_new, spec=False, on_logits=None):
    """greedy decoding after the prompt (lg: its last logits): chain steps, or with spec, a multi-row verify pass
    whenever prompt lookup proposes a draft.  Returns (tokens, decode passes)."""
    out, passes = [], 0
    while len(out) < max_new:
        if on_logits:
            on_logits(lg)
        nxt = int(np.argmax(lg))
        out.append(nxt)
        if nxt in STOP or len(out) >= max_new:
            break
        d = lookup(ids + out, m.pre.nt - 1) if spec else []
        passes += 1
        if not d:
            lg = m.step(nxt)
            continue
        L = m.rows([nxt] + d, logits=True)
        j = 0
        while j < len(d) and int(np.argmax(L[j])) == d[j] and d[j] not in STOP and len(out) < max_new:
            if on_logits:
                on_logits(L[j])
            out.append(d[j])
            j += 1
        m.pos -= len(d) - j  # rows past the first miss are dropped (their KV entries get overwritten)
        lg = L[j]
        if len(out) >= max_new:
            break
    return out, passes


def translate_bulk(m, prompts, max_new, streams=2):
    """greedy decoding of many prompts (token lists) on the fused rows: a pass's rows are of any texts, one for each
    text that decodes, the rest for prompts; a finished text's slot goes to the next one.  `streams` passes, each with
    slots of its own, overlap: one's attention runs on the host during another's launch.  (outputs, passes, rows used)"""
    R, todo, out = m.pre.nt, collections.deque(enumerate(prompts)), [None] * len(prompts)
    slots = [[None] * R for _ in range(streams)]  # a text: [index, caches, position, tokens to feed, output]
    free, live, passes, used = [], [], 0, 0

    def begin(s):
        nonlocal passes, used
        for k in range(R):
            if slots[s][k] is None and todo:
                i, p = todo.popleft()
                slots[s][k] = [i, free.pop() if free else [HostBuf(C.CACHE) for _ in range(m.R.L)], 0, list(p), []]
        act = [x for x in slots[s] if x]
        if not act:
            return
        spare, toks, segs = R - len(act), [], []
        for x in act:
            n = min(1 + spare, len(x[3]))
            spare -= n - 1
            segs.append((x[1], len(toks), len(toks) + n, x[2]))
            toks += x[3][:n]
            x[2:4] = x[2] + n, x[3][n:]
        gen = m._pass_fused(s, toks, 0, True, segs=segs)
        name, W = next(gen)
        live.append([s, gen, name, m.pre.start(s, name, W), act, segs])
        passes, used = passes + 1, used + len(toks)

    for s in range(streams):
        begin(s)
    while live:
        for e in list(live):
            s, gen, name, run, act, segs = e
            raw = m.pre.result(s, name, run)
            try:
                name, W = gen.send(raw)
                e[2:4] = name, m.pre.start(s, name, W)
                continue
            except StopIteration as fin:
                L = fin.value
            for x, (_, _, b, _) in zip(act, segs):
                if x[3]:  # more of its prompt to come
                    continue
                t = int(np.argmax(L[b - 1]))
                x[4].append(t)
                x[3] = [t]
                if t in STOP or len(x[4]) >= max_new or x[2] >= C.MAXLEN:
                    out[x[0]] = x[4]
                    free.append(x[1])
                    slots[s][slots[s].index(x)] = None
            live.remove(e)
            begin(s)
    return out, passes, used


def cmd_bulk(a):
    """translate a file's lines"""
    texts = [t.rstrip("\n") for t in open(a.input)]
    lines = [i for i, t in enumerate(texts) if t.strip()]
    todo = tokenizer_call(a.checkpoint, "encode", [prompt(texts[i], a.target) for i in lines]) if lines else []
    m = ChainModel(a.checkpoint, a.qdir, a.bdir, streams=a.streams, chain=False, rows=32)
    assert m.fused, "bulk needs the fused kinds for 32 rows: plamo3_chain.py build"
    if "HOSTOPS_THREADS" not in os.environ:
        m.ops.hostops_threads(4)  # a launch's rows of attention: 1.5x the tokens/s of one thread (16 rows)
    t0 = time.time()
    out, passes, used = translate_bulk(m, todo, a.max_new, a.streams)
    dt, n, np_ = time.time() - t0, sum(map(len, out)), sum(map(len, todo))
    res = [""] * len(texts)
    if out:
        for i, y in zip(lines, tokenizer_call(a.checkpoint, "decode", [[t for t in o if t not in STOP] for o in out])):
            res[i] = y.replace("\n", " ")
    with open(a.output, "w") as f:
        f.writelines(t + "\n" for t in res)
    print(f"{len(todo)} texts, {np_} prompt and {n} output tokens in {dt:.1f} s: {n / dt:.0f} output tokens/s "
          f"({(n + np_) / dt:.0f} with prompts); {passes} passes, {used / max(passes, 1) / m.pre.nt:.0%} of the rows used")


def cmd_shortlist(a):
    """adds `vocab` to draft heads: the most frequent output tokens of medusa_train.py gen's files, most frequent first"""
    n = np.zeros(C.VOCAB, np.int64)
    for f in a.gen:
        for line in open(f):
            d = json.loads(line)
            np.add.at(n, np.array(d["ids"][d["p"]:]), 1)
    np.savez(a.out, vocab=np.argsort(-n, kind="stable")[:a.size].astype(np.int32),
             **{k: v for k, v in np.load(a.heads).items() if k != "vocab"})


def cmd_run(a):
    ids = tokenizer_call(a.checkpoint, "encode", prompt(a.text, a.target))
    fused = (Path(a.bdir) / "rmid").exists()  # then with draft heads every pass is a tree
    m = ChainModel(a.checkpoint, a.qdir, a.bdir, streams=a.streams, npu_attn=not a.host_attn,
                   chain=not (a.medusa and fused))
    if a.medusa:
        m.load_medusa(a.medusa)
    logits = []
    t0 = time.time()
    lg = start(m, ids)
    tp = time.time() - t0
    if a.medusa:
        out, passes, trees = decode_tree(m, lg, a.max_new, logits.append)
    else:
        out, passes = decode(m, ids, lg, a.max_new, spec=a.spec, on_logits=logits.append)
    td = time.time() - t0 - tp
    print(f"prompt {len(ids)} tokens in {tp:.2f} s; {len(out)} tokens in {passes} decode passes "
          f"({len(out) / max(passes, 1):.2f} a pass), {td / max(len(out) - 1, 1) * 1e3:.1f} ms/token")
    if a.medusa:
        print(f"draft trees: {trees} of the passes")
    print("output:", tokenizer_call(a.checkpoint, "decode", [t for t in out if t not in STOP]))
    if a.check:
        ref = reference_logits(a.checkpoint, ids + out[:-1], first=len(ids) - 1)
        same = sum(int(np.argmax(ref[j]) == out[j]) for j in range(len(out)))
        err = [np.abs(ref[j] - logits[j]).max() / np.abs(ref[j]).max() for j in range(len(out))]
        print(f"reference greedy = ours: {same} of {len(out)}; logit error median {np.median(err):.3f} "
              f"(worst {max(err):.3f})")


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    sp = ap.add_subparsers(dest="cmd", required=True)
    b = sp.add_parser("build")
    b.add_argument("bdir")
    r = sp.add_parser("run")
    r.add_argument("checkpoint")
    r.add_argument("qdir")
    r.add_argument("bdir")
    r.add_argument("--text", default="会議は来週の月曜日に変更されました。")
    r.add_argument("--target", default="en")
    r.add_argument("--max-new", type=int, default=64)
    r.add_argument("--check", action="store_true")
    r.add_argument("--streams", type=int, default=8, help="multi-row passes in flight (1: one after another)")
    r.add_argument("--spec", action="store_true", help="prompt-lookup drafts verified in multi-row passes")
    r.add_argument("--medusa", metavar="HEADS.npz", help="draft trees from Medusa heads (npu-zenpu/plamo3/medusa_train.py)")
    r.add_argument("--host-attn", action="store_true", help="decode attention on the host between launches")
    k = sp.add_parser("bulk", help="translate a file's lines, up to 32 texts a pass (needs the fused kinds)")
    for x in ("checkpoint", "qdir", "bdir", "input", "output"):
        k.add_argument(x)
    k.add_argument("--target", default="en")
    k.add_argument("--max-new", type=int, default=256)
    k.add_argument("--streams", type=int, default=2, help="passes in flight")
    v = sp.add_parser("shortlist", help=cmd_shortlist.__doc__)
    v.add_argument("heads")
    v.add_argument("out")
    v.add_argument("gen", nargs="+")
    v.add_argument("--size", type=int, default=32768)
    a = ap.parse_args()
    if a.cmd == "shortlist":
        cmd_shortlist(a)
    elif a.cmd == "bulk":
        cmd_bulk(a)
    elif a.cmd == "build":
        import aie.iron as iron
        from aie.iron.device import NPU2
        iron.set_current_device(NPU2())
        C.build(a.bdir)
        import rows_design
        for rows in (16, 32):
            rows_design.build(rows_dir(a.bdir, rows), rows)
    else:
        cmd_run(a)


if __name__ == "__main__":
    main()
