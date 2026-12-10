#!/usr/bin/env python3
"""PLaMo 3 Translate 2B on the XDNA2 NPU with the fused chain (chain_design.py): 25 launches a token.

  python plamo3_chain.py build BDIR
  TOKENIZER_PYTHON=... python plamo3_chain.py run CKPT QDIR BDIR --text "..." --target en [--check]
"""
import argparse, math, sys, time
from pathlib import Path
import numpy as np

HERE = Path(__file__).parent
sys.path.insert(0, str(HERE))
sys.path.insert(0, str(HERE.parent / "hexagon-llm" / "common"))  # plamo3_reference, llm_reference
import chain_design as C
from plamo3_xdna import STOP, prompt, reference_logits, tokenizer_call


class ChainRows:
    """8-token GEMMs on the chain's xclbin (its rows_<shape> instruction streams).  An arena per stream and shape,
    its config written once: a pass stages x into xs[s][name] ([k/512][256][8][2] bf16 pairs), start(s, name, W)
    submits, result(s, name, run) waits -> raw [n/16, 8, 16].  With several streams, other passes' launches wait in
    the device's queue while the host works on one pass's."""

    def __init__(self, rt, bdir, streams=8):
        import pyxrt
        self.rt, self.nt, self.dirs = rt, C.NT, pyxrt.xclBOSyncDirection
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
        b = self.rt.buf(1, q.size // 2 // C.CODEB * C.CHUNKB)
        b.a[:] = C.pack_rows(q)
        b.to_dev()
        return b

    def start(self, s, name, W):
        ar = self.ar[s][name]
        ar.bo.sync(self.dirs.XCL_BO_SYNC_BO_TO_DEVICE, C.SHAPES[name][1] * self.nt * 2, C.A_X * 4)
        return self.rt.start("rows_" + name, ar, W)

    def result(self, s, name, run):
        import pyxrt
        st = run.wait(60000)
        if st != pyxrt.ert_cmd_state.ERT_CMD_STATE_COMPLETED:
            raise RuntimeError(f"rows_{name}: {st}")
        n, ar = C.SHAPES[name][0], self.ar[s][name]
        ar.bo.sync(self.dirs.XCL_BO_SYNC_BO_FROM_DEVICE, n * self.nt * 4, C.A_Y * 4)
        return ar.a[C.A_Y:C.A_Y + n * self.nt].reshape(n // C.ROWS, self.nt, C.ROWS)


class ChainModel:
    def __init__(self, ckpt, qdir, bdir, max_len=4096, streams=8):
        import plamo3_reference as R
        import pyxrt
        from xdna_rt import Runner
        self.pyxrt = pyxrt
        self.R = r = R.Plamo3Reference.from_checkpoint(ckpt)
        self.rt = Runner(Path(bdir) / "mid" / "final.xclbin")
        for k in C.KINDS:
            self.rt.add_insts(k, Path(bdir) / k / "insts.bin")
        t = time.time()
        Z = [np.load(Path(qdir) / f"{i:02d}.npz") for i in range(r.L)]
        zh = np.load(Path(qdir) / "head.npz")
        qkv = [C.pack_matrix(z["qkv_q"], z["qkv_s"].reshape(-1)) for z in Z]
        order = C.gu_order()
        self.wts = {}

        def bo(mats):
            flat = C.pack_launch(mats)
            b = self.rt.buf(1, flat.size)
            b.a[:] = flat
            b.to_dev()
            return b

        self.wts["first"] = bo([qkv[0]])
        for i in range(r.L):
            z = Z[i]
            last = qkv[i + 1] if i + 1 < r.L else C.pack_matrix(zh["q"], zh["s"].reshape(-1))
            self.wts[i] = bo([C.pack_matrix(z["o_q"], z["o_s"].reshape(-1)),
                              C.pack_matrix(z["gu_q"], z["gu_s"].reshape(-1), order),
                              C.pack_matrix(z["d_q"], z["d_s"].reshape(-1)), last])
        self.pre = None
        if (Path(bdir) / "rows_qkv").exists():  # multi-row passes on the chain's own xclbin
            self.pre = ChainRows(self.rt, bdir, streams)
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
        # an arena per launch kind and layer, its gains and config written once: a step only writes the attention
        # output and the residual stream
        self.arenas = []
        for i in range(-1, r.L):
            b = self.rt.buf(0, C.ARENA * 4, np.float32)
            a = b.a
            a[:] = 0
            if i < 0:
                a[C.A_CFG:C.A_CFG + C.CFGN].view(np.int32)[:] = C.cfg_words("first")
                a[C.A_GNEXT:C.A_GNEXT + C.HID] = self.g0
            else:
                a[C.A_CFG:C.A_CFG + C.CFGN].view(np.int32)[:] = C.cfg_words("last" if i == r.L - 1 else "mid")
                for off, gain in zip((C.A_GPM, C.A_GPRE, C.A_GPOST, C.A_GNEXT), self.gains[i]):
                    a[off:off + C.HID] = gain
            b.to_dev()
            self.arenas.append(b)
        self.qn1 = [1.0 + p(i, "mixer.q_norm") for i in range(r.L)]
        self.kn1 = [1.0 + p(i, "mixer.k_norm") for i in range(r.L)]
        self.ops = _hostops()
        self.scale = np.float32(1.0 / math.sqrt(r.hd))
        self.embed = r.src.f32("model.embed_tokens.weight")
        r._cache.clear()
        self.k = np.zeros((r.L, r.nkv, max_len, r.hd), np.float32)
        self.v = np.zeros((r.L, r.nkv, max_len, r.hd), np.float32)
        self.pos = 0
        self.t_npu = 0.0
        self.launches = 0

    def _sync(self, buf, off, n, to_dev):
        d = self.pyxrt.xclBOSyncDirection
        buf.bo.sync(d.XCL_BO_SYNC_BO_TO_DEVICE if to_dev else d.XCL_BO_SYNC_BO_FROM_DEVICE, n * 4, off * 4)

    def _launch(self, kind, arena, wts, g_last):
        t = time.perf_counter()
        self.rt.run(kind, arena, wts)
        self.t_npu += time.perf_counter() - t
        self.launches += 1
        self._sync(arena, C.A_H2, C.HID + g_last * C.NCORE * C.ROWS, False)
        return arena.a[C.A_LAST:C.A_LAST + g_last * C.NCORE * C.ROWS]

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

    def _attn(self, i, qkv, pos0, rows, cs, out):
        """layer i's attention of positions pos0 .. pos0+rows-1 (hostops.c): qkv [rows][4096] (address) -> k/v into
        the cache, bf16 [rows][3072] into out; cs: (local, full) rope tables, [rows][256] each"""
        r = self.R
        full = (i + 1) % r.pattern == 0
        window = 0 if full or r.window is None else r.window
        rc = self.ops.attn_rows(qkv, rows, r.nh, r.nkv, r.hd, pos0, window, cs[1 if full else 0].ctypes.data,
                                self.qn1[i].ctypes.data, self.kn1[i].ctypes.data, self.k[i].ctypes.data,
                                self.v[i].ctypes.data, self.k.shape[2], float(self.scale), out)
        assert rc == 0, "hostops.c: unsupported attention shape"

    def _pass(self, s, toks, pos, logits):
        """one multi-row pass of up to R tokens at positions pos.. on stream s, as a generator: it stages a launch's
        input, yields (name, W) and is sent the raw output.  Writes the KV caches; returns the logits of every row
        [len(toks), vocab] with logits, else None."""
        r, R, o, st, xs = self.R, self.pre.nt, self.ops, self.st[s], self.pre.xs[s]
        n = len(toks)
        assert 0 < n <= R <= 16
        P = lambda x: x.ctypes.data
        fold, fold2, h, qkv, att = P(st["fold"]), P(st["fold2"]), st["h"], P(st["qkv"]), P(st["att"])
        Xq, Xo, Xg, Xd, Xh = (P(xs[k]) for k in ("qkv", "o", "gu", "d", "head"))
        h[:] = 0
        h[:n] = self.embed[toks]
        tabs = [self._rope_cs(pos + j) for j in range(n)]
        cs = [np.stack([t[k] for t in tabs]) for k in (0, 1)]
        for i in range(r.L):
            w = self.pw[i]
            gpm, gpre, gpost, _ = self.gains[i]
            gin = self.g0 if i == 0 else self.gains[i - 1][3]
            o.stage_rows(P(h), n, R, C.HID, P(gin), Xq, fold)
            raw = yield "qkv", w["qkv"][0]
            o.finish_rows(P(raw), C.QKV, R, fold, P(w["qkv"][1]), qkv, C.QKV)
            self._attn(i, qkv, pos, n, cs, att)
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
        o.stage_rows(P(h), n, R, C.HID, P(self.gains[r.L - 1][3]), Xh, fold)
        hn = self.phead[0][1].size
        out = np.empty((R, hn * len(self.phead)), np.float32)
        for j, (W, sc) in enumerate(self.phead):
            raw = yield "head", W
            o.finish_rows(P(raw), hn, R, fold, P(sc), P(out) + j * hn * 4, out.shape[1])
        return out[:n]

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
        r = self.R
        prev = self.arenas[0]
        prev.a[C.A_H:C.A_H + C.HID] = self.embed[tok]
        self._sync(prev, C.A_H, C.HID, True)
        self._launch("first", prev, self.wts["first"], 8)
        cs = self._rope_cs(self.pos)
        for i in range(r.L):
            ar = self.arenas[i + 1]
            a = ar.a
            self._attn(i, prev.a[C.A_LAST:].ctypes.data, self.pos, 1, cs, a[C.A_ATT:].ctypes.data)
            a[C.A_H:C.A_H + C.HID] = prev.a[C.A_H2:C.A_H2 + C.HID]
            self._sync(ar, C.A_ATT, C.ATTN // 2, True)
            self._sync(ar, C.A_H, C.HID, True)
            last = i == r.L - 1
            qkv = self._launch("last" if last else "mid", ar, self.wts[i], 210 if last else 8)
            prev = ar
        self.pos += 1
        return qkv.copy()


def _hostops():
    """hostops.c, built on first use (gcc) next to the source"""
    import ctypes, subprocess
    src, so = HERE / "hostops.c", HERE / "hostops.so"
    if not so.exists() or so.stat().st_mtime < src.stat().st_mtime:
        subprocess.run(["gcc", "-O3", "-march=native", "-fassociative-math", "-fno-signed-zeros", "-fno-trapping-math",
                        "-fopenmp", "-shared", "-fPIC", "-o", str(so), str(src), "-lm"], check=True)
    lib = ctypes.CDLL(str(so))
    P, I, F = ctypes.c_void_p, ctypes.c_int, ctypes.c_float
    sig = {"attn_rows": ([P, I, I, I, I, I, I, P, P, P, P, P, I, F, P], I),
           "stage_rows": ([P, I, I, I, P, P, P], None),
           "stage_bf16": ([P, I, I, I, P, P], None),
           "finish_rows": ([P, I, I, P, P, P, I], None),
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


def cmd_run(a):
    ids = tokenizer_call(a.checkpoint, "encode", prompt(a.text, a.target))
    m = ChainModel(a.checkpoint, a.qdir, a.bdir, streams=a.streams)
    logits = []
    t0 = time.time()
    lg = start(m, ids)
    tp = time.time() - t0
    out, passes = decode(m, ids, lg, a.max_new, spec=a.spec, on_logits=logits.append)
    td = time.time() - t0 - tp
    print(f"prompt {len(ids)} tokens in {tp:.2f} s; {len(out)} tokens in {passes} decode passes "
          f"({len(out) / max(passes, 1):.2f} a pass), {td / max(len(out) - 1, 1) * 1e3:.1f} ms/token")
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
    a = ap.parse_args()
    if a.cmd == "build":
        import aie.iron as iron
        from aie.iron.device import NPU2
        iron.set_current_device(NPU2())
        C.build(a.bdir)
    else:
        cmd_run(a)


if __name__ == "__main__":
    main()
