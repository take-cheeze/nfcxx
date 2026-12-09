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
from plamo3_xdna import STOP, bf16_round, prompt, reference_logits, tokenizer_call


class ChainModel:
    def __init__(self, ckpt, qdir, bdir, max_len=4096, pdir=None):
        import plamo3_reference as R
        import pyxrt
        from xdna_rt import Runner
        self.pyxrt = pyxrt
        self.R = r = R.Plamo3Reference.from_checkpoint(ckpt)
        self.rt = Runner(Path(bdir) / "mid" / "final.xclbin")
        for k in C.KINDS:
            self.rt.add_insts(k, Path(bdir) / k / "insts.bin")
        self.arena = self.rt.buf(0, C.ARENA * 4, np.float32)
        self.arena.a[:] = 0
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
        if pdir is not None:
            import prefill_design as PD
            self.pre = PD.MultiRow(pdir)
            self.pw = [{m: (self.pre.weight(z[m + "_q"]), z[m + "_s"].reshape(-1).astype(np.float32))
                        for m in ("qkv", "o", "gu", "d")} for z in Z]
            hn = PD.SHAPES["head"][0]  # the LM head in PD.HEAD_PARTS launches (for verify passes)
            self.phead = [(self.pre.weight(zh["q"][j:j + hn]), zh["s"].reshape(-1)[j:j + hn].astype(np.float32))
                          for j in range(0, PD.VOCAB, hn)]
        print(f"weights packed in {time.time() - t:.1f} s", flush=True)
        g = lambda name: r.w(name).astype(np.float32)
        p = lambda i, n: g(f"model.layers.layers.{i}.{n}.weight")
        self.gains = {}
        for i in range(r.L):
            nxt = (1.0 + p(i + 1, "pre_mixer_norm")) if i + 1 < r.L else (1.0 + g("model.norm.weight"))
            self.gains[i] = (0.2 + p(i, "post_mixer_norm"), 1.0 + p(i, "pre_mlp_norm"),
                             1.0 / 5 ** 1.5 + p(i, "post_mlp_norm"), nxt)
        self.g0 = 1.0 + p(0, "pre_mixer_norm")
        self.qn1 = [1.0 + p(i, "mixer.q_norm") for i in range(r.L)]
        self.kn1 = [1.0 + p(i, "mixer.k_norm") for i in range(r.L)]
        self.scale = np.float32(1.0 / math.sqrt(r.hd))
        self.embed = r.src.f32("model.embed_tokens.weight")
        r._cache.clear()
        self.k = np.zeros((r.L, r.nkv, max_len, r.hd), np.float32)
        self.v = np.zeros((r.L, r.nkv, max_len, r.hd), np.float32)
        self.pos = 0
        self.t_npu = 0.0
        self.launches = 0

    def _sync(self, off, n, to_dev):
        d = self.pyxrt.xclBOSyncDirection
        self.arena.bo.sync(d.XCL_BO_SYNC_BO_TO_DEVICE if to_dev else d.XCL_BO_SYNC_BO_FROM_DEVICE, n * 4, off * 4)

    def _launch(self, kind, wts, g_last):
        a = self.arena.a
        a[C.A_CFG:C.A_CFG + 3].view(np.int32)[:] = (1, 0, g_last) if kind != "first" else (0, 1, g_last)
        self._sync(0, C.A_H2, True)
        t = time.perf_counter()
        self.rt.run(kind, self.arena, wts)
        self.t_npu += time.perf_counter() - t
        self.launches += 1
        self._sync(C.A_H2, C.HID + g_last * C.NCORE * C.ROWS, False)
        return a[C.A_LAST:C.A_LAST + g_last * C.NCORE * C.ROWS]

    def _rope_tables(self, pos):
        """cos and signed sin for this position: x*cos + roll(x, 64)*sin_s == the reference's rotate_half form."""
        r = self.R
        out = []
        for full in (False, True):
            inv = r.inv_full if full else r.inv_local
            conc = r.conc if full else 1.0
            f = pos * inv
            c = np.concatenate([np.cos(f), np.cos(f)]) * conc
            sn = np.sin(f) * conc
            out.append((c.astype(np.float32), np.concatenate([-sn, sn]).astype(np.float32)))
        return out

    def _attention(self, i, qkv, tabs, pos=None):
        r = self.R
        pos = self.pos if pos is None else pos
        hd, half = r.hd, r.hd // 2
        nq, nk = r.nh * hd, r.nkv * hd
        full = (i + 1) % r.pattern == 0
        cos, sin = tabs[1 if full else 0]

        def norm_rope(x, gain):
            x = x * (1.0 / np.sqrt((x * x).mean(-1, keepdims=True) + 1e-6)) * gain
            return x * cos + np.concatenate([x[:, half:], x[:, :half]], axis=1) * sin

        q = norm_rope(qkv[:nq].reshape(r.nh, hd), self.qn1[i])
        self.k[i, :, pos] = norm_rope(qkv[nq:nq + nk].reshape(r.nkv, hd), self.kn1[i])
        self.v[i, :, pos] = qkv[nq + nk:].reshape(r.nkv, hd)
        lo = 0 if full or r.window is None else max(0, pos - r.window + 1)
        K = self.k[i, :, lo:pos + 1]
        V = self.v[i, :, lo:pos + 1]
        s = np.matmul(q.reshape(r.nkv, r.nh // r.nkv, hd), K.transpose(0, 2, 1)) * self.scale
        s = np.exp(s - s.max(-1, keepdims=True))
        s /= s.sum(-1, keepdims=True)
        return np.matmul(s, V).reshape(-1)

    def _attention_rows(self, i, qkv, pos0, n, tabs):
        """attention of n consecutive rows (positions pos0..) of one layer: their k/v go into the cache first, then
        one masked matmul over the cache."""
        r = self.R
        hd, half = r.hd, r.hd // 2
        nq, nk = r.nh * hd, r.nkv * hd
        full = (i + 1) % r.pattern == 0
        cos = np.stack([tabs[j][1 if full else 0][0] for j in range(n)])[:, None]  # [n, 1, hd]
        sin = np.stack([tabs[j][1 if full else 0][1] for j in range(n)])[:, None]

        def norm_rope(x, gain):  # x [n, heads, hd]
            x = x * (1.0 / np.sqrt((x * x).mean(-1, keepdims=True) + 1e-6)) * gain
            return x * cos + np.concatenate([x[..., half:], x[..., :half]], axis=-1) * sin

        q = norm_rope(qkv[:n, :nq].reshape(n, r.nh, hd), self.qn1[i])
        k = norm_rope(qkv[:n, nq:nq + nk].reshape(n, r.nkv, hd), self.kn1[i])
        self.k[i, :, pos0:pos0 + n] = k.transpose(1, 0, 2)
        self.v[i, :, pos0:pos0 + n] = qkv[:n, nq + nk:].reshape(n, r.nkv, hd).transpose(1, 0, 2)
        end = pos0 + n
        lo = 0 if full or r.window is None else max(0, pos0 - r.window + 1)
        K = self.k[i, :, lo:end]
        V = self.v[i, :, lo:end]
        g = r.nh // r.nkv
        qq = q.reshape(n, r.nkv, g, hd).transpose(1, 0, 2, 3).reshape(r.nkv, n * g, hd)
        s = np.matmul(qq, K.transpose(0, 2, 1)) * self.scale  # [nkv, n*g, T]
        kp = np.arange(lo, end)[None, :]
        qp = np.repeat(np.arange(pos0, end), g)[:, None]
        seen = kp <= qp
        if not full and r.window is not None:
            seen &= kp > qp - r.window
        s = np.where(seen[None], s, -np.inf)
        s = np.exp(s - s.max(-1, keepdims=True))
        s /= s.sum(-1, keepdims=True)
        o = np.matmul(s, V).reshape(r.nkv, n, g, hd).transpose(1, 0, 2, 3)
        return o.reshape(n, nq)

    def _pmv(self, name, w, x):
        """multi-row GEMM: x [R, K] float32 -> [R, n] (bf16 inputs, int4 weights, row scales)."""
        W, s = w
        xb, xr = bf16_round(x)
        t = time.perf_counter()
        self.pre.stage(name, xb)
        raw = self.pre.run(name, W)
        self.t_npu += time.perf_counter() - t
        self.launches += 1
        return self.pre.finish(raw, 136.0 * xr.sum(1, dtype=np.float64).astype(np.float32), s)

    def _head_rows(self, x):
        """the LM head for R rows of the final-normed stream: x [R, HID] -> logits [R, vocab]"""
        xb, xr = bf16_round(x)
        fold = 136.0 * xr.sum(1, dtype=np.float64).astype(np.float32)
        t = time.perf_counter()
        self.pre.stage("head", xb)
        out = np.empty((self.pre.nt, len(self.phead), self.phead[0][1].size), np.float32)
        for j, (W, s) in enumerate(self.phead):
            self.pre.finish(self.pre.run("head", W), fold, s, out=out[:, j])
        self.t_npu += time.perf_counter() - t
        self.launches += len(self.phead)
        return out.reshape(self.pre.nt, -1)

    def rows(self, toks, logits=False):
        """up to R tokens at positions pos.. through all layers in one multi-row pass; KV caches and the position
        advance by len(toks).  With logits, returns the next-token logits of every row [len(toks), vocab]."""
        r, R = self.R, self.pre.nt
        n = len(toks)
        assert 0 < n <= R

        def rms(x, g):
            return x * (1.0 / np.sqrt((x * x).mean(-1, keepdims=True) + 1e-6)) * g

        h = np.zeros((R, C.HID), np.float32)
        h[:n] = self.embed[toks]
        tabs = [self._rope_tables(self.pos + j) for j in range(n)]
        for i in range(r.L):
            w = self.pw[i]
            gpm, gpre, gpost, _ = self.gains[i]
            gin = self.g0 if i == 0 else self.gains[i - 1][3]
            qkv = self._pmv("qkv", w["qkv"], rms(h, gin))
            att = np.zeros((R, C.ATTN), np.float32)
            att[:n] = self._attention_rows(i, qkv, self.pos, n, tabs)
            h = h + rms(self._pmv("o", w["o"], att), gpm)
            gu = self._pmv("gu", w["gu"], rms(h, gpre))
            g = gu[:, :C.INTER]
            act = g / (1 + np.exp(-g)) * gu[:, C.INTER:]
            h = h + rms(self._pmv("d", w["d"], act), gpost)
        self.pos += n
        if logits:
            return self._head_rows(rms(h, self.gains[r.L - 1][3]))[:n]

    def prefill(self, toks):
        """Prompt tokens through multi-row passes (no logits): KV caches and positions advance."""
        for a in range(0, len(toks), self.pre.nt):
            self.rows(toks[a:a + self.pre.nt])

    def step(self, tok):
        a = self.arena.a
        a[C.A_H:C.A_H + C.HID] = self.embed[tok]
        a[C.A_GNEXT:C.A_GNEXT + C.HID] = self.g0
        qkv = self._launch("first", self.wts["first"], 8).copy()
        tabs = self._rope_tables(self.pos)
        for i in range(self.R.L):
            att = self._attention(i, qkv, tabs)
            a[C.A_ATT:C.A_ATT + C.ATTN // 2].view(np.uint16)[:] = bf16_round(att)[0]
            a[C.A_H:C.A_H + C.HID] = a[C.A_H2:C.A_H2 + C.HID]
            gpm, gpre, gpost, gnext = self.gains[i]
            a[C.A_GPM:C.A_GPM + C.HID] = gpm
            a[C.A_GPRE:C.A_GPRE + C.HID] = gpre
            a[C.A_GPOST:C.A_GPOST + C.HID] = gpost
            a[C.A_GNEXT:C.A_GNEXT + C.HID] = gnext
            last = i == self.R.L - 1
            qkv = self._launch("last" if last else "mid", self.wts[i], 210 if last else 8).copy()
        self.pos += 1
        return qkv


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
    if m.pre is not None:
        m.prefill(ids[:-1])
    else:
        for tok in ids[:-1]:
            m.step(tok)
    return m.step(ids[-1])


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
    m = ChainModel(a.checkpoint, a.qdir, a.bdir, pdir=a.prefill)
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
    r.add_argument("--prefill", help="prefill_design.py build dir: the prompt in multi-token passes")
    r.add_argument("--spec", action="store_true", help="prompt-lookup drafts verified in multi-row passes (--prefill)")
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
