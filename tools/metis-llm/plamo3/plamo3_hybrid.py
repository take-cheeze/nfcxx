"""PLaMo 3 decode with the matrix products on the Metis card (our own AxScript programs) and the rest on the host.

The Voyager SDK compiles LLMs for batch 1 only. Decode is bound by streaming the 2.3 GB of int8 weights, which
costs the same for one row as for sixteen, so this path runs B translations at once: every weight matrix
(qkv, o, gate_up, down per layer) is a card-DDR constant of an int8 GEMM program (`metis_gemm.py`), fed B rows.

Numerics (`pack`): weights int8 symmetric per output channel; activations int8 per row (dynamic absmax) on the
host; the card returns the raw int32 dot products as fp16 (scaled by 2**-12 to stay in range), and the host
applies both scales. RMSNorms, q/k norms, RoPE, attention over the KV cache, SiLU, residuals and the embedding stay
in float on the host; the LM head is a card GEMM too. `SimGemm` does the card's arithmetic on the host for accuracy checks.

    python plamo3_hybrid.py pack CHECKPOINT PACKED_DIR       # int8 weights and float tensors as .npy
    python plamo3_hybrid.py pack-gptq PACKED_DIR OUT_DIR --gptq GPTQ_DIR   # GPTQ int8 matrices in place of RTN
    python plamo3_hybrid.py sim PACKED_DIR EVAL.jsonl [--batch 8]   # host-simulated card vs float references
    python plamo3_hybrid.py run PACKED_DIR EVAL.jsonl --card CARD.axm [--batch 16]   # on the card
"""

import argparse
import json
import math
import os
import sys
import time

import numpy as np
import torch

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from metis_gemm import OUT_SCALE, parts_of  # noqa: E402
from metis_gemm import SPLIT_LO as LO  # noqa: E402  the low int8 part of an activation row: the residual times LO

EPS = 1e-6
MATS = ("qkv", "o", "gu", "down")
STOP = (1, 16)


def quantize_cols(w):
    """w [N, K] (out, in) float -> int8 [K, N] and per-output scale [N]."""
    s = np.maximum(np.abs(w).max(axis=1), 1e-8) / 127.0
    q = np.clip(np.rint(w / s[:, None]), -127, 127).astype(np.int8)
    return np.ascontiguousarray(q.T), s.astype(np.float32)


def pack(ckpt, out):
    sys.path.insert(0, os.path.join(os.path.dirname(os.path.abspath(__file__)), "..", "..", "hexagon-llm", "common"))
    import plamo3_reference as R

    ref = R.Plamo3Reference.from_checkpoint(ckpt)
    os.makedirs(out, exist_ok=True)
    c = ref.c
    json.dump(c, open(os.path.join(out, "config.json"), "w"))
    save = lambda name, a: np.save(os.path.join(out, name + ".npy"), a)  # noqa: E731
    save("embed", ref.w("model.embed_tokens.weight").astype(np.float32))
    save("lm_head", ref.w("lm_head.weight").astype(np.float32))
    q, s = quantize_cols(ref.w("lm_head.weight"))
    save("head.q", q)
    save("head.s", s)
    save("norm", ref.w("model.norm.weight") + 1.0)
    for i in range(ref.L):
        p = f"model.layers.layers.{i}."
        for name, src in (("qkv", "mixer.qkv_proj"), ("o", "mixer.o_proj"), ("gu", "mlp.gate_up_proj"),
                          ("down", "mlp.down_proj")):
            q, s = quantize_cols(ref.w(p + src + ".weight"))
            save(f"l{i}.{name}.q", q)
            save(f"l{i}.{name}.s", s)
        for name, src, off in (("n_attn", "pre_mixer_norm", 1.0), ("n_post_attn", "post_mixer_norm", 0.2),
                               ("n_mlp", "pre_mlp_norm", 1.0), ("n_post_mlp", "post_mlp_norm", 1 / 5**1.5),
                               ("n_q", "mixer.q_norm", 1.0), ("n_k", "mixer.k_norm", 1.0)):
            save(f"l{i}.{name}", (ref.w(p + src + ".weight") + off).astype(np.float32))
        print(f"layer {i}", flush=True)


def pack_gptq(packed, gptq, out):
    """A copy of PACKED (symlinks) with the layer matrices from plamo3_gptq.py --bits 8 --group 0 (per layer
    <i>.npz: <key>_q [out, in] int8, <key>_s [1, out])."""
    os.makedirs(out, exist_ok=True)
    for f in os.listdir(packed):
        if not os.path.exists(os.path.join(out, f)):
            os.symlink(os.path.abspath(os.path.join(packed, f)), os.path.join(out, f))
    for i in range(json.load(open(os.path.join(packed, "config.json")))["num_hidden_layers"]):
        z = np.load(os.path.join(gptq, f"{i:02d}.npz"))
        for m, k in (("qkv", "qkv"), ("o", "o"), ("gu", "gu"), ("down", "d")):
            for suf, a in (("q", np.ascontiguousarray(z[k + "_q"].T)), ("s", z[k + "_s"][0].astype(np.float32))):
                f = os.path.join(out, f"l{i}.{m}.{suf}.npy")
                if os.path.islink(f):
                    os.unlink(f)
                np.save(f, a)


class Packed:
    def __init__(self, d):
        self.d = d
        self.c = json.load(open(os.path.join(d, "config.json")))
        self.L = self.c["num_hidden_layers"]

    def np(self, name, mmap=True):
        return np.load(os.path.join(self.d, name + ".npy"), mmap_mode="r" if mmap else None)

    def t(self, name):
        return torch.from_numpy(np.array(self.np(name)))


class FloatGemm:
    """Checks the host code: x @ W in float, with W the int8 weights times their scales (mode "w8") or the
    checkpoint's float weights (mode "exact", from CHECKPOINT); activations are not quantized."""

    def __init__(self, packed, mode, ckpt=None):
        self.packed, self.mode, self.w = packed, mode, {}
        if mode == "exact":
            sys.path.insert(0, os.path.join(os.path.dirname(os.path.abspath(__file__)), "..", "..", "hexagon-llm",
                                            "common"))
            import plamo3_reference as R

            self.ref = R.Plamo3Reference.from_checkpoint(ckpt)

    def weight(self, i, m):
        if (i, m) not in self.w:
            if m == "head":
                w = self.packed.t("lm_head").T if self.mode == "exact" else (
                    self.packed.t("head.q").float() * self.packed.t("head.s"))
            elif self.mode == "exact":
                src = {"qkv": "mixer.qkv_proj", "o": "mixer.o_proj", "gu": "mlp.gate_up_proj", "down": "mlp.down_proj"}
                w = torch.from_numpy(np.array(self.ref.w(f"model.layers.layers.{i}.{src[m]}.weight"))).T
            else:
                w = self.packed.t(f"l{i}.{m}.q").float() * self.packed.t(f"l{i}.{m}.s")
            self.w[i, m] = w.contiguous()
        return self.w[i, m]


class SimGemm:
    """The card's arithmetic on the host: int8 x int8 -> exact int dot -> fp16 of dot * OUT_SCALE."""

    def __init__(self, packed, mant_bits=None):
        self.mant_bits = mant_bits  # round each output to this many mantissa bits (the card's DPU: float18)
        self.w = {(i, m): torch.from_numpy(np.array(packed.np(f"l{i}.{m}.q"))).double()
                  for i in range(packed.L) for m in MATS}
        self.w[None, "head"] = torch.from_numpy(np.array(packed.np("head.q"))).double()

    def __call__(self, i, m, xq):
        y = xq.double() @ self.w[i, m]
        if self.mant_bits:
            mant, ex = torch.frexp(y)
            y = torch.ldexp(torch.round(mant * 2.0**self.mant_bits) / 2.0**self.mant_bits, ex)
        return (y * OUT_SCALE).to(torch.float16)


class CardGemm:
    """The card: card_build.py's model (one graph per layer matrix). Rows beyond the compiled row count run in
    chunks; outputs come back [core][K part][row][core's columns] and are summed over the K parts."""

    def __init__(self, axm, device_id=0):
        from axelera.runtime import Context

        self.meta = json.load(open(axm + ".json"))
        self.cores, self.rows, self.split = self.meta["cores"], self.meta["rows"], self.meta.get("split", False)
        self.ctx = Context()
        self.conn = self.ctx.device_connect(self.ctx.list_devices()[device_id], num_sub_devices=self.cores)
        self.inst = self.conn.load_model_instance(self.ctx.load_model(axm), num_sub_devices=self.cores,
                                                  aipu_cores=self.cores)
        self.buf = {}
        for m, (K, N) in self.meta["shapes"].items():
            P = parts_of(K)
            self.buf[m] = (K, N, P, np.zeros(((2 if self.split else 1) * self.rows, K // 64, 64), np.int8),
                           np.zeros((self.cores, P * self.rows, N // self.cores // 64, 64), np.float16))
        self.calls = 0

    def __call__(self, i, m, xq, lo=None):
        """xq [rows, K] int8 -> [rows, N] float (the dot products times OUT_SCALE); with a split model also lo
        [rows, K], and the result is the dot of (xq + lo / SPLIT_LO)."""
        K, N, P, x, o = self.buf[m]
        R, C = self.rows, self.cores
        xq = xq.numpy() if hasattr(xq, "numpy") else xq
        lo = lo.numpy() if hasattr(lo, "numpy") else lo
        out = torch.empty((xq.shape[0], N))
        for a in range(0, xq.shape[0], R):
            n = min(R, xq.shape[0] - a)
            x[:n] = xq[a:a + n].reshape(n, K // 64, 64)
            x[n:R] = 0
            if self.split:
                x[R:R + n] = lo[a:a + n].reshape(n, K // 64, 64)
                x[R + n:] = 0
            self.inst._run_graph(graph=m if i is None else f"l{i}_{m}", inputs=[x], outputs=[o])
            self.calls += 1
            y = torch.from_numpy(o).view(C, P, R, N // C)[:, :, :n]  # [core, K part, row, the core's columns]
            y = (y[:, 0] if P == 1 else y.float().sum(1)).permute(1, 0, 2)
            out[a:a + n] = y.reshape(n, N)  # one pass: reorder and fp16 -> fp32
        return out


def rms(x, g):
    return x * torch.rsqrt(x.pow(2).mean(-1, keepdim=True) + EPS) * g


def rot(x):
    h = x.shape[-1] // 2
    return torch.cat([-x[..., h:], x[..., :h]], -1)


class Hybrid:
    def __init__(self, packed, gemm, ctx=512, split=True):
        self.p, self.gemm, self.ctx, self.split = packed, gemm, ctx, split
        self.gemm_time = 0.0
        self.prof = {}  # host time by section of forward
        c = packed.c
        self.H, self.I, self.nh, self.nkv, self.hd = (c["hidden_size"], c["intermediate_size"],
                                                     c["num_attention_heads"], c["num_key_value_heads"], c["head_dim"])
        self.embed = packed.np("embed")
        self.norm = packed.t("norm")
        self.n = {(i, k): packed.t(f"l{i}.{k}") for i in range(packed.L)
                  for k in ("n_attn", "n_post_attn", "n_mlp", "n_post_mlp", "n_q", "n_k")}
        self.s = {(i, m): packed.t(f"l{i}.{m}.s") for i in range(packed.L) for m in MATS}
        # the LM head is one more int8 GEMM (per-row activations like the others: a host int8 Linear quantizes
        # the whole batch with one scale, which makes a row's logits depend on the other rows)
        self.s[None, "head"] = packed.t("head.s")
        sys.path.insert(0, os.path.join(os.path.dirname(os.path.abspath(__file__)), "..", "..", "hexagon-llm",
                                        "common"))
        import plamo3_reference as R

        r = R.Plamo3Reference(c, None)
        pos = np.arange(ctx, dtype=np.float64)
        self.rope = {}
        for full, inv, conc in ((False, r.inv_local, 1.0), (True, r.inv_full, r.conc)):
            f = np.outer(pos, inv)
            emb = np.concatenate([f, f], -1)
            self.rope[full] = (torch.from_numpy((np.cos(emb) * conc).astype(np.float32)),
                               torch.from_numpy((np.sin(emb) * conc).astype(np.float32)))
        self.full = [(i + 1) % c["sliding_window_pattern"] == 0 for i in range(packed.L)]

    def _t(self, name, t0):
        t = time.perf_counter()
        self.prof[name] = self.prof.get(name, 0.0) + t - t0
        return t

    def linear(self, i, m, x):
        """x [M, K] float -> [M, N] float through the int8 card GEMM."""
        t = time.perf_counter()
        try:
            return self._linear(i, m, x)
        finally:
            self.gemm_time += time.perf_counter() - t

    def _linear(self, i, m, x):
        t0 = time.perf_counter()
        if isinstance(self.gemm, FloatGemm):
            return x @ self.gemm.weight(i, m)
        sx = x.abs().amax(-1, keepdim=True).clamp_min(1e-8) / 127.0
        y = x / sx  # |y| <= 127, so the rounded parts need no clamping
        hi = torch.round(y)
        if not self.split:
            y = self.gemm(i, m, hi.to(torch.int8)).float()
            return y * (sx / OUT_SCALE) * self.s[i, m]
        # two int8 rows a row (x = sx * (hi + lo / LO)): ~15-bit activations, the weights are streamed once
        lo = y.sub_(hi).mul_(LO).round_()  # |residual| <= 1/2: |lo| <= 127
        if getattr(self.gemm, "split", False):  # the card combines hi and lo (half the output to send back)
            hi, lo = hi.to(torch.int8), lo.to(torch.int8)
            t0 = self._t("quantize", t0)
            y = self.gemm(i, m, hi, lo)
            t0 = time.perf_counter()
            y.mul_(sx / OUT_SCALE).mul_(self.s[i, m])
            self._t("dequantize", t0)
            return y
        else:
            y = self.gemm(i, m, torch.cat([hi, lo]).to(torch.int8)).float()
            n = x.shape[0]
            y = y[:n] + y[n:] / LO
        return y * (sx / OUT_SCALE) * self.s[i, m]

    def forward(self, ids, pos, kv, lens):
        """One step for B sequences: ids [B, T] at positions pos [B, T]; kv[i] = (K, V) [B, nkv, ctx, hd]; lens [B]
        tokens already cached. Rows are B * T; attention is causal within T. Returns last-position logits [B, V]."""
        B, T = ids.shape
        h = torch.from_numpy(self.embed[ids.reshape(-1).numpy()].astype(np.float32))
        qd, kd = self.nh * self.hd, self.nkv * self.hd
        g = self.nh // self.nkv
        for i in range(self.p.L):
            t0 = time.perf_counter()
            x = rms(h, self.n[i, "n_attn"])
            t0 = self._t("norm", t0)
            qkv = self.linear(i, "qkv", x)
            t0 = time.perf_counter()
            q = qkv[:, :qd].reshape(B, T, self.nh, self.hd)
            k = qkv[:, qd:qd + kd].reshape(B, T, self.nkv, self.hd)
            v = qkv[:, qd + kd:].reshape(B, T, self.nkv, self.hd)
            q, k = rms(q, self.n[i, "n_q"]), rms(k, self.n[i, "n_k"])
            cos, sin = self.rope[self.full[i]]
            cs, sn = cos[pos][:, :, None], sin[pos][:, :, None]
            q, k = q * cs + rot(q) * sn, k * cs + rot(k) * sn
            t0 = self._t("qk norm+rope", t0)
            K, V = kv[i]
            if T == 1:  # decode: one indexed write for all sequences
                K[torch.arange(B), :, lens] = k[:, 0]
                V[torch.arange(B), :, lens] = v[:, 0]
            else:
                for b in range(B):
                    K[b, :, lens[b]:lens[b] + T] = k[b].transpose(0, 1)
                    V[b, :, lens[b]:lens[b] + T] = v[b].transpose(0, 1)
            t0 = self._t("cache write", t0)
            S = int(lens.max()) + T
            if T == 1:
                # decode: the g query heads of a KV head are the rows of one product with the cache as it lies
                # ([B, nkv, S, hd] slices, contiguous a head): no broadcast copy of the cache
                mask = torch.where(torch.arange(S)[None] <= lens[:, None], 0.0, -math.inf)[:, None, None]
                qq = q.reshape(B, self.nkv, g, self.hd) * (1.0 / math.sqrt(self.hd))
                s = torch.matmul(qq, K[:, :, :S].transpose(-1, -2)) + mask  # [B, nkv, g, S]
                att = torch.matmul(torch.softmax(s, -1), V[:, :, :S]).reshape(B, qd)
            else:
                kp = torch.arange(S)[None, None, :]
                qp = (lens[:, None] + torch.arange(T)[None])[:, :, None]
                mask = torch.where(kp <= qp, 0.0, -math.inf)  # [B, T, S]
                qq = q.reshape(B, T, self.nkv, g, self.hd).permute(0, 2, 3, 1, 4)  # [B, nkv, g, T, hd]
                s = qq @ K[:, :, None, :S].transpose(-1, -2) / math.sqrt(self.hd) + mask[:, None, None]
                att = torch.softmax(s, -1) @ V[:, :, None, :S]  # [B, nkv, g, T, hd]
                att = att.permute(0, 3, 1, 2, 4).reshape(B * T, qd)
            t0 = self._t("attention", t0)
            o = self.linear(i, "o", att)
            t0 = time.perf_counter()
            h = h + rms(o, self.n[i, "n_post_attn"])
            x = rms(h, self.n[i, "n_mlp"])
            t0 = self._t("norm", t0)
            gu = self.linear(i, "gu", x)
            t0 = time.perf_counter()
            act = torch.nn.functional.silu(gu[:, :self.I]) * gu[:, self.I:]
            t0 = self._t("silu", t0)
            d = self.linear(i, "down", act)
            t0 = time.perf_counter()
            h = h + rms(d, self.n[i, "n_post_mlp"])
            self._t("norm", t0)
        last = rms(h.reshape(B, T, self.H)[:, -1], self.norm)
        return self.linear(None, "head", last)

    def prefill(self, prompts, kv):
        """All prompts at once from position 0: their tokens are the rows of one pass (the card GEMMs see
        sum(len) rows), attention runs a prompt at a time. Fills kv[i][..][b, :, :len]. Returns the last logits."""
        lens = [len(p) for p in prompts]
        ids = np.concatenate([np.asarray(p) for p in prompts])
        pos = torch.cat([torch.arange(n) for n in lens])
        h = torch.from_numpy(self.embed[ids].astype(np.float32))
        R = h.shape[0]
        qd, kd = self.nh * self.hd, self.nkv * self.hd
        g = self.nh // self.nkv
        starts = np.concatenate([[0], np.cumsum(lens)])
        for i in range(self.p.L):
            qkv = self.linear(i, "qkv", rms(h, self.n[i, "n_attn"]))
            q = rms(qkv[:, :qd].reshape(R, self.nh, self.hd), self.n[i, "n_q"])
            k = rms(qkv[:, qd:qd + kd].reshape(R, self.nkv, self.hd), self.n[i, "n_k"])
            v = qkv[:, qd + kd:].reshape(R, self.nkv, self.hd)
            cos, sin = self.rope[self.full[i]]
            cs, sn = cos[pos][:, None], sin[pos][:, None]
            q, k = q * cs + rot(q) * sn, k * cs + rot(k) * sn
            K, V = kv[i]
            att = torch.empty(R, qd)
            for b, (a, e) in enumerate(zip(starts[:-1], starts[1:])):
                T = e - a
                K[b, :, :T], V[b, :, :T] = k[a:e].transpose(0, 1), v[a:e].transpose(0, 1)
                qq = q[a:e].reshape(T, self.nkv, g, self.hd).permute(1, 2, 0, 3)  # [nkv, g, T, hd]
                mask = torch.full((T, T), -math.inf).triu(1)
                sc = qq @ K[b, :, None, :T].transpose(-1, -2) / math.sqrt(self.hd) + mask
                att[a:e] = (torch.softmax(sc, -1) @ V[b, :, None, :T]).permute(2, 0, 1, 3).reshape(T, qd)
            h = h + rms(self.linear(i, "o", att), self.n[i, "n_post_attn"])
            gu = self.linear(i, "gu", rms(h, self.n[i, "n_mlp"]))
            h = h + rms(self.linear(i, "down", torch.nn.functional.silu(gu[:, :self.I]) * gu[:, self.I:]),
                        self.n[i, "n_post_mlp"])
        return self.linear(None, "head", rms(h[torch.as_tensor(starts[1:] - 1)], self.norm))

    def new_cache(self, B):
        return [(torch.zeros(B, self.nkv, self.ctx, self.hd), torch.zeros(B, self.nkv, self.ctx, self.hd))
                for _ in range(self.p.L)]

    def generate(self, prompts, max_new):
        """Greedy translation of several prompts at once: one prefill of all of them (`prefill`), then all rows
        decode together. Returns the new ids per prompt, cut after the stop token."""
        B = len(prompts)
        kv = self.new_cache(B)
        lens = torch.tensor([len(p) for p in prompts])
        nxt = self.prefill(prompts, kv).argmax(-1)
        outs = [[int(nxt[b])] for b in range(B)]
        done = [outs[b][-1] in STOP for b in range(B)]
        for _ in range(max_new - 1):
            if all(done):
                break
            logit = self.forward(nxt[:, None], lens[:, None], kv, lens)
            lens += 1
            nxt = logit.argmax(-1)
            for b in range(B):
                if not done[b]:
                    outs[b].append(int(nxt[b]))
                    done[b] = outs[b][-1] in STOP
        return outs


def sim(packed_dir, eval_path, batch, mode="w8a16", ckpt=None, card=None, mant_bits=None):
    p = Packed(packed_dir)
    if card:
        gemm = CardGemm(card)
    else:
        gemm = SimGemm(p, mant_bits) if mode.startswith("w8a") else FloatGemm(p, mode, ckpt)
    model = Hybrid(p, gemm, split=mode != "w8a8")
    rows = [json.loads(line) for line in open(eval_path)]
    same = agree = total = ntok = 0
    t = time.time()
    for a in range(0, len(rows), batch):
        chunk = rows[a:a + batch]
        with torch.no_grad():
            outs = model.generate([r["ids"] for r in chunk], max(len(r["ref"]) for r in chunk))
        ntok += sum(len(o) for o in outs)
        for r, out in zip(chunk, outs):
            ref = r["ref"]
            out = out[:len(ref)]
            k = next((i for i, (u, v) in enumerate(zip(out, ref)) if u != v), min(len(out), len(ref)))
            same += out == ref
            agree += k
            total += len(ref)
        dt = time.time() - t
        print("host:", {k: round(v, 1) for k, v in sorted(model.prof.items(), key=lambda kv: -kv[1])}, flush=True)
        print(f"{a + len(chunk)} rows: {same} identical, {agree}/{total} tokens before the first difference; "
              f"{ntok} tokens in {dt:.1f}s ({ntok / dt:.1f} tok/s, GEMMs {model.gemm_time:.1f}s)", flush=True)


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("cmd", choices=["pack", "pack-gptq", "sim", "run"])
    ap.add_argument("a")
    ap.add_argument("b")
    ap.add_argument("--batch", type=int, default=8)
    ap.add_argument("--mode", default="w8a16", choices=["w8a16", "w8a8", "w8", "exact"])
    ap.add_argument("--checkpoint", help="for --mode exact")
    ap.add_argument("--gptq", help="pack-gptq: plamo3_gptq.py output (int8, per channel)")
    ap.add_argument("--card", help="run: card_build.py's .axm")
    ap.add_argument("--mant-bits", type=int, help="sim: round GEMM outputs to this many mantissa bits")
    a = ap.parse_args()
    if a.cmd == "pack":
        pack(a.a, a.b)
    elif a.cmd == "pack-gptq":
        pack_gptq(a.a, a.gptq, a.b)
    else:
        sim(a.a, a.b, a.batch, a.mode, a.checkpoint, a.card if a.cmd == "run" else None, a.mant_bits)


if __name__ == "__main__":
    main()
