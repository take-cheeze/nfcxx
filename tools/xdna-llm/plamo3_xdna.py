#!/usr/bin/env python3
"""PLaMo 3 Translate 2B decode on the AMD XDNA2 NPU (Strix Halo): int4 GPTQ GEMVs on the NPU, the rest on the host.

Every weight byte (the four projections of 24 layers and the LM head, 1.3 GB int4) streams through the NPU's
gemv xclbin (gemv_design.py); one hardware context serves every shape with a per-shape instruction stream.
The host does the norms, RoPE, attention over its KV cache, SiLU and the residual adds.

  python plamo3_xdna.py build BDIR                       # 5 instruction streams + the xclbin
  TOKENIZER_PYTHON=... python plamo3_xdna.py run CKPT QDIR BDIR --text "..." --target en [--check]
"""
import argparse, json, math, os, subprocess, sys, time
from pathlib import Path
import numpy as np

HERE = Path(__file__).parent
sys.path.insert(0, str(HERE))
sys.path.insert(0, str(HERE.parent / "hexagon-llm" / "common"))  # plamo3_reference, llm_reference

STOP = (1, 16)
SHAPES = {"qkv": (4096, 2560), "o": (2560, 3072), "gu": (20480, 2560), "d": (2560, 10240), "head": (107520, 2560)}


def prompt(text, target):
    return ("<|plamo:tag|>dataset<|plamo:msg|>translation<|plamo:tag|>input<|plamo:msg|>%s"
            "<|plamo:tag|>output<|plamo:key|>lang<|plamo:val|>%s<|plamo:msg|>" % (text, target))


def tokenizer_call(checkpoint, what, payload):
    """encode a text (or a list of them), decode a token list (or a list of them)"""
    code = ("import importlib.util, json, os, sys\n"
            "c = sys.argv[1]\n"
            "spec = importlib.util.spec_from_file_location('tp', os.path.join(c, 'tokenization_plamo.py'))\n"
            "tp = importlib.util.module_from_spec(spec); spec.loader.exec_module(tp)\n"
            "t = tp.Plamo3Tokenizer(vocab_file=os.path.join(c, 'tokenizer.jsonl'))\n"
            "p = json.loads(sys.stdin.read())\n"
            "print(json.dumps(t(p, add_special_tokens=True)['input_ids'] if sys.argv[2] == 'encode' else "
            "[t.decode(x, skip_special_tokens=True) for x in p] if p and isinstance(p[0], list) else "
            "t.decode(p, skip_special_tokens=True)))\n")
    python = os.environ.get("TOKENIZER_PYTHON", sys.executable)
    r = subprocess.run([python, "-c", code, checkpoint, what], input=json.dumps(payload), capture_output=True,
                       text=True, check=True)
    return json.loads(r.stdout.strip().splitlines()[-1])


def bf16_round(x):
    """float32 -> (bf16 bits uint16, the bf16 values as float32), round to nearest even."""
    u = np.ascontiguousarray(x, np.float32).view(np.uint32)
    b = ((u + 0x7FFF + ((u >> 16) & 1)) >> 16).astype(np.uint16)
    return b, (b.astype(np.uint32) << 16).view(np.float32)


class Gemv:
    """The NPU side: one context, an instruction stream per matrix shape, weights resident in host-only BOs."""

    def __init__(self, bdir):
        import gemv_design as G
        from xdna_rt import Runner
        self.G = G
        self.rt = Runner(Path(bdir) / "qkv" / "final.xclbin")
        for s in SHAPES:
            self.rt.add_insts(s, Path(bdir) / s / "insts.bin")
        self.X = self.rt.buf(0, G.XWORDS * 4, np.int32)
        self.Y = self.rt.buf(2, G.NCORE * G.OUTMAX * 4, np.float32)
        self.t_npu = 0.0
        self.calls = 0

    def weight(self, q):
        n, k = q.shape
        b = self.rt.buf(1, n * k // 2)
        b.a[:] = self.G.pack(q, n, k)
        b.to_dev()
        return b

    def __call__(self, name, W, scale, x):
        G = self.G
        n, k = SHAPES[name]
        g = n // (G.NCORE * G.ROWS)
        xb, xr = bf16_round(x)
        X = self.X.a
        X[0], X[1] = g, k // G.KC
        X.view(np.uint16)[2 * G.XHDR:2 * G.XHDR + k] = xb
        self.X.to_dev()
        t = time.perf_counter()
        self.rt.run(name, self.X, W, self.Y)
        self.t_npu += time.perf_counter() - t
        self.calls += 1
        self.Y.from_dev()
        raw = self.Y.a.reshape(G.NCORE, G.OUTMAX)[:, :g * G.ROWS].reshape(-1)
        return scale * (raw - np.float32(136.0 * xr.astype(np.float64).sum()))


class Plamo3Xdna:
    def __init__(self, ckpt, qdir, bdir, max_len=1024, host=False):
        import plamo3_reference as R
        self.R = R.Plamo3Reference.from_checkpoint(ckpt)
        r = self.R
        self.host = host
        self.npu = None if host else Gemv(bdir)
        self.W = []
        t = time.time()
        for i in range(r.L):
            z = np.load(Path(qdir) / f"{i:02d}.npz")
            self.W.append({m: (self._weight(z[m + "_q"]), z[m + "_s"].reshape(-1).astype(np.float32))
                           for m in ("qkv", "o", "gu", "d")})
        z = np.load(Path(qdir) / "head.npz")
        self.head = (self._weight(z["q"]), z["s"].reshape(-1).astype(np.float32))
        print(f"weights packed in {time.time() - t:.1f} s", flush=True)
        self.norm = {}
        for i in range(r.L):
            p = f"model.layers.layers.{i}."
            self.norm[i] = {n: r.w(p + n + ".weight") for n in
                            ("pre_mixer_norm", "post_mixer_norm", "pre_mlp_norm", "post_mlp_norm",
                             "mixer.q_norm", "mixer.k_norm")}
        self.final_norm = r.w("model.norm.weight")
        self.embed = r.src.f32("model.embed_tokens.weight")
        r._cache.clear()
        self.max_len = max_len
        self.k = np.zeros((r.L, r.nkv, max_len, r.hd), np.float32)
        self.v = np.zeros((r.L, r.nkv, max_len, r.hd), np.float32)
        self.pos = 0
        self.t_host = 0.0

    def _weight(self, q):
        return q if self.host else self.npu.weight(q)

    def mv(self, name, w, x):
        W, s = w
        if self.host:  # same math on the host: bf16 activations, int4 codes, per-row scales
            _, xr = bf16_round(x)
            return s * (W.astype(np.float32) @ xr)
        return self.npu(name, W, s, x)

    def step(self, tok):
        r, pos = self.R, self.pos
        h = self.embed[tok].astype(np.float32)[None]
        nq, nk = r.nh * r.hd, r.nkv * r.hd
        g = r.nh // r.nkv
        for i in range(r.L):
            nm, w = self.norm[i], self.W[i]
            full = (i + 1) % r.pattern == 0
            x = r.rms(h, nm["pre_mixer_norm"], 1.0)[0]
            qkv = self.mv("qkv", w["qkv"], x)
            q = qkv[:nq].reshape(r.nh, 1, r.hd)
            k = qkv[nq:nq + nk].reshape(r.nkv, 1, r.hd)
            v = qkv[nq + nk:].reshape(r.nkv, 1, r.hd)
            q = r.rope(r.rms(q, nm["mixer.q_norm"], 1.0), np.array([pos]), full)
            k = r.rope(r.rms(k, nm["mixer.k_norm"], 1.0), np.array([pos]), full)
            self.k[i, :, pos] = k[:, 0]
            self.v[i, :, pos] = v[:, 0]
            lo = 0 if full or r.window is None else max(0, pos - r.window + 1)
            K = self.k[i, :, lo:pos + 1]
            V = self.v[i, :, lo:pos + 1]
            s = np.einsum("kgd,ktd->kgt", q.reshape(r.nkv, g, r.hd), K) / math.sqrt(r.hd)
            s = np.exp(s - s.max(-1, keepdims=True))
            s /= s.sum(-1, keepdims=True)
            att = np.einsum("kgt,ktd->kgd", s, V).reshape(-1)
            o = self.mv("o", w["o"], att)
            h = h + r.rms(o[None], nm["post_mixer_norm"], 1.0 / 5)
            x = r.rms(h, nm["pre_mlp_norm"], 1.0)[0]
            gu = self.mv("gu", w["gu"], x)
            a = gu[:r.I] / (1 + np.exp(-gu[:r.I])) * gu[r.I:]
            m = self.mv("d", w["d"], a)
            h = h + r.rms(m[None], nm["post_mlp_norm"], 1.0 / 5 ** 1.5)
        x = r.rms(h, self.final_norm, 1.0)[0]
        self.pos += 1
        return self.mv("head", self.head, x)


def reference_logits(checkpoint, ids, first=0):
    import plamo3_reference as R
    model = R.Plamo3Reference.from_checkpoint(checkpoint)
    h = model.w("model.embed_tokens.weight")[np.asarray(ids)].astype(np.float32)
    model._cache.clear()
    for i in range(model.L):
        h = model.layer(i, h)
        model._cache.clear()
    h = model.rms(h[first:], model.w("model.norm.weight"), 1.0)
    return h @ model.w("lm_head.weight").T


def cmd_build(a):
    import aie.iron as iron
    from aie.iron.device import NPU2
    import gemv_design as G
    iron.set_current_device(NPU2())
    for s, (n, k) in SHAPES.items():
        t = time.time()
        G.build(Path(a.bdir) / s, n, k, a.wdepth)
        print(f"{s}: {time.time() - t:.1f} s", flush=True)


def cmd_run(a):
    ids = tokenizer_call(a.checkpoint, "encode", prompt(a.text, a.target))
    m = Plamo3Xdna(a.checkpoint, a.qdir, a.bdir, host=a.host)
    t0 = time.time()
    for tok in ids[:-1]:
        m.step(tok)
    lg = m.step(ids[-1])
    tp = time.time() - t0
    out, steps, logits = [], [], [lg]
    npu0 = m.npu.t_npu if m.npu else 0.0
    while len(out) < a.max_new:
        nxt = int(np.argmax(lg))
        out.append(nxt)
        if nxt in STOP:
            break
        t = time.perf_counter()
        lg = m.step(nxt)
        steps.append(time.perf_counter() - t)
        logits.append(lg)
    gen = len(steps)
    print(f"prompt {len(ids)} tokens in {tp:.2f} s; {gen} decode steps, {np.mean(steps)*1e3:.1f} ms/token "
          f"(median {np.median(steps)*1e3:.1f})" + (f", NPU GEMV {(m.npu.t_npu-npu0)/max(gen,1)*1e3:.1f} ms/token"
                                                     if m.npu else ""))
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
    b.add_argument("--wdepth", type=int, default=2)
    r = sp.add_parser("run")
    r.add_argument("checkpoint")
    r.add_argument("qdir")
    r.add_argument("bdir")
    r.add_argument("--text", default="会議は来週の月曜日に変更されました。")
    r.add_argument("--target", default="en")
    r.add_argument("--max-new", type=int, default=64)
    r.add_argument("--check", action="store_true")
    r.add_argument("--host", action="store_true", help="the same int4 math on the host (no NPU)")
    a = ap.parse_args()
    {"build": cmd_build, "run": cmd_run}[a.cmd](a)


if __name__ == "__main__":
    main()
