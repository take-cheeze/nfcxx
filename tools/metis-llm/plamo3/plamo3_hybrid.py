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
    python plamo3_hybrid.py calib PACKED_DIR CAL_IDS.npy --out ACT_SCALES.json   # for card_build.py --mlp
"""

import argparse
import json
import math
import os
import sys
import threading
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
    """The card's arithmetic on the host: int8 x int8 -> int dot -> fp16 of dot * OUT_SCALE (float32 weights: half the
    memory of float64; a dot's float32 rounding, ~1e-6 relative, is far under the fp16 output's)."""

    def __init__(self, packed, mant_bits=None):
        self.mant_bits = mant_bits  # round each output to this many mantissa bits (the card's DPU: float18)
        self.w = {(i, m): torch.from_numpy(np.array(packed.np(f"l{i}.{m}.q"))).float()
                  for i in range(packed.L) for m in MATS}
        self.w[None, "head"] = torch.from_numpy(np.array(packed.np("head.q"))).float()

    def __call__(self, i, m, xq):
        y = xq.float() @ self.w[i, m]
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
        # the fused model's I/O through dmabufs (-0.3 ms a call); its graphs need no lock (`_frun`)
        self.dma = bool(self.meta.get("fused"))
        self.inst = self.conn.load_model_instance(self.ctx.load_model(axm), num_sub_devices=self.cores,
                                                  aipu_cores=self.cores, input_dmabuf=self.dma,
                                                  output_dmabuf=self.dma)
        if self.dma:  # one allocator, made here: two threads making their own at once lost a buffer
            from axelera.runtime import DmaBufAllocator

            self.alloc = DmaBufAllocator()
        self.local = threading.local()  # each thread its own input/output buffers
        self.lock = threading.Lock()  # one graph on the card at a time; the host work around it overlaps
        self.calls = 0
        self.hio = self.meta.get("host_io")
        if self.hio:
            self._host_io()

    @property
    def buf(self):
        b = getattr(self.local, "buf", None)
        if b is None:
            b = self.local.buf = {}
            for m, (K, N) in self.meta["shapes"].items():
                P = 1 if self.meta.get("psum") else parts_of(K)  # psum: the card sums the K parts
                b[m] = (K, N, P, np.zeros(((2 if self.split else 1) * self.rows, K // 64, 64), np.int8),
                        np.zeros((self.cores, P * self.rows, N // self.cores // 64, 64), np.float16))
        return b

    def mlp(self, i, xq, lo, sx):
        """The whole MLP of layer i on the card (`card_build.py --mlp`): down(silu(x Wg sg) * (x Wu su)) for x as in
        `swiglu`. Returns [rows, H] float (the cores' partial products summed, all scales applied but down's)."""
        return self.swiglu(i, xq, lo, sx, mlp=True)

    def swiglu(self, i, xq, lo, sx, mlp=False):
        """silu(x Wg sg) * (x Wu su) of layer i on the card (`swiglu_kernel.py`): xq / lo [rows, K] int8 parts of x,
        sx [rows] its row scales. Returns [rows, I] float."""
        K, N2 = self.meta["shapes"]["gu"]
        R, C = self.rows, self.cores
        # output columns: the cores' x C (with the sum on the card: H in all, a quarter a core)
        I = self.meta["shapes"]["down"][1] * (1 if self.meta.get("mlp_sum") else C) if mlp else N2 // 2
        b = getattr(self.local, "sw", None)
        if b is None:
            raw = np.zeros(2 * R * K + R * 64 * 4, np.uint8)  # the graph's input: x rows, then the row scales
            b = self.local.sw = (raw, raw[:2 * R * K].view(np.int8).reshape(2 * R, K),
                                 raw[2 * R * K:].view(np.float32).reshape(R, 64),
                                 np.zeros((C, R, I // C), np.float16))
        raw, x, sxb, o = b
        xq, lo = (t.numpy() if hasattr(t, "numpy") else t for t in (xq, lo))
        sx = sx.numpy() if hasattr(sx, "numpy") else sx
        out = torch.empty((xq.shape[0], I // C if mlp and not self.meta.get("mlp_sum") else I))
        for a in range(0, xq.shape[0], R):
            n = min(R, xq.shape[0] - a)
            x[0:2 * n:2], x[1:2 * n:2], x[2 * n:] = xq[a:a + n], lo[a:a + n], 0
            sxb[:n], sxb[n:] = sx[a:a + n].reshape(n, 1), 0
            with self.lock:
                self.inst._run_graph(graph=f"l{i}_gu", inputs=[raw], outputs=[o])
                self.calls += 1
            if mlp and self.meta.get("mlp_sum"):  # summed on the card: core c returns column quarter c
                out[a:a + n] = torch.from_numpy(o[:, :n]).permute(1, 0, 2).reshape(n, -1)
                out[a:a + n] *= self.meta["mlp"][i] / OUT_SCALE
            elif mlp:  # the cores' partial down products, times OUT_SCALE and over act's scale
                out[a:a + n] = torch.from_numpy(o[:, :n]).float().sum(0) * (self.meta["mlp"][i] / OUT_SCALE)
            else:
                out[a:a + n] = torch.from_numpy(o[:, :n]).permute(1, 0, 2).reshape(n, I)
        return out

    def _fill(self, x, xq, lo, a, n):
        """Rows a .. a + n of xq (and lo) into the graph input x."""
        R, K = self.rows, xq.shape[1]
        if self.split and self.meta.get("interleave"):  # a row's hi and lo parts adjacent
            x[0:2 * n:2] = xq[a:a + n].reshape(n, K // 64, 64)
            x[1:2 * n:2] = lo[a:a + n].reshape(n, K // 64, 64)
            x[2 * n:] = 0
        elif self.split:  # older models: the lo parts R rows after the hi parts
            x[:n] = xq[a:a + n].reshape(n, K // 64, 64)
            x[n:R] = 0
            x[R:R + n] = lo[a:a + n].reshape(n, K // 64, 64)
            x[R + n:] = 0
        else:
            x[:n] = xq[a:a + n].reshape(n, K // 64, 64)
            x[n:R] = 0

    def head_gmax(self, xq, lo):
        """The LM head with its logits reduced on the card (`card_build.py --head-gmax`, `post_kernels.gmax`): per row,
        core and group of GB column blocks, each lane's largest logit (times its column scale, over the row's scale).
        Returns [rows, cores, groups, 64] float."""
        K, N, P, x, _ = self.buf["head"]
        R, C, GB = self.rows, self.cores, self.meta["head_gmax"]
        G = N // C // 64 // GB
        o = getattr(self.local, "hg", None)
        if o is None:
            o = self.local.hg = np.zeros((C, R, G, 64), np.float16)
        xq = xq.numpy() if hasattr(xq, "numpy") else xq
        lo = lo.numpy() if hasattr(lo, "numpy") else lo
        out = torch.empty((xq.shape[0], C, G, 64))
        for a in range(0, xq.shape[0], R):
            n = min(R, xq.shape[0] - a)
            self._fill(x, xq, lo, a, n)
            with self.lock:
                self.inst._run_graph(graph="head", inputs=[x], outputs=[o])
                self.calls += 1
            out[a:a + n] = torch.from_numpy(o[:, :n]).permute(1, 0, 2, 3)
        return out

    # the fused model (`fused_build.py`): a graph a layer, the residual stream on the card, a stream per group
    def _dbuf(self, shape, dtype):
        """A dmabuf for a fused graph's input or output: (fd, bytes, the numpy array mapped onto it)."""
        import mmap

        with self.lock:
            fd = self.alloc.allocate(shape, dtype)
        n = int(np.prod(shape)) * np.dtype(dtype).itemsize
        return fd, n, np.frombuffer(mmap.mmap(fd, n), dtype).reshape(shape)

    def _host_io(self):
        """A `fused_build.py --host-io` model: find its io pool on the card (the runtime does not tell) and check it
        before anything is written there: random rows the runtime uploads as each group's h must read back from the
        address found."""
        import ctypes
        import glob

        import host_kernels

        cd = self.cd = host_kernels.build("card_dma")
        assert cd is not None, "a --host-io model needs a C++ compiler for card_dma.cpp"
        cd.cd_watch.argtypes, cd.cd_watched.restype = [ctypes.c_size_t], ctypes.c_uint64
        cd.cd_open.argtypes = [ctypes.c_char_p, ctypes.c_int]
        cd.cd_xfer.argtypes = [ctypes.c_int, ctypes.c_uint64, ctypes.c_size_t, ctypes.c_int]
        devs = sorted(d for d in glob.glob("/dev/metis-*") if not os.path.islink(d))
        assert len(devs) == 1, f"--host-io: one card expected, found {devs}"
        self.dev = devs[0].encode()
        Y, shape = self.hio, (self.rows, self.meta["shapes"]["o"][1] // 64, 64)
        h, back = self._dbuf(shape, np.float16), self._dbuf(shape, np.float16)
        self.pool = None
        for g in range(self.meta["groups"]):
            h[2][:] = np.random.default_rng(g).standard_normal(shape)
            assert cd.cd_watch(h[1]), "card_dma: libaxldev's ioctl not found"
            self._frun(f"start_g{g}", [h], [])
            at = cd.cd_watched()
            assert at, "card_dma: the runtime's upload was not seen"
            assert self.pool in (None, at - Y[f"B{g}"]), "card_dma: the groups' buffers are not in one pool"
            self.pool = at - Y[f"B{g}"]
            self._move(back, f"B{g}", False)
            assert (back[2] == h[2]).all(), "card_dma: the pool is not where the runtime's upload went"

    def _move(self, buf, name, write):
        """A whole buffer to (write) or from the io pool's buffer `name`, beside whatever the card computes."""
        with self.lock:
            fds = self.__dict__.setdefault("_fds", {})
            f = fds.get(buf[0])
            if f is None:
                f = fds[buf[0]] = self.cd.cd_open(self.dev, buf[0])
                assert f >= 0, os.strerror(-f)
        r = self.cd.cd_xfer(f, self.pool + self.hio[name], buf[1], int(write))
        assert r == 0, (name, os.strerror(-r))

    def _frun(self, graph, ins, outs):
        """Run a fused graph on dmabufs. No lock: the groups' graphs touch disjoint card buffers, and with two
        threads calling at once one's transfers overlap the other's compute (two threads alternating layer calls:
        7.35 ms a call under a lock, 6.49 without; the outputs identical)."""
        from axelera.runtime import axruntime as axr

        arg = lambda bs: (axr.Argument * len(bs))(*(axr.Argument(ptr=0, fd=f, offset=0, size=n) for f, n, _ in bs))
        res = axr.run_graph_model_instance(self.inst._obj, graph.encode(), arg(ins), len(ins), arg(outs), len(outs))
        assert res.value == axr.Result.SUCCESS, (graph, res)
        self.calls += 1

    def _fused(self):
        b = getattr(self.local, "fu", None)
        if b is None:
            with self.lock:
                g = self.groups_used = getattr(self, "groups_used", -1) + 1
            assert g < self.meta["groups"], "more serving threads than the fused model has groups"
            R, C, H = self.rows, self.cores, self.meta["shapes"]["o"][1]
            Nq, Nh = self.meta["shapes"]["qkv"][1], self.meta["shapes"]["head"][1]
            b = self.local.fu = {
                "g": g, "h": self._dbuf((R, H // 64, 64), np.float16),
                "att": self._dbuf((2 * R, self.meta["shapes"]["o"][0] // 64, 64), np.int8),
                "qkv": self._dbuf((C, R, Nq // C // 64, 64), np.float16),
                "gmax": self._dbuf((C, R, Nh // C // 64 // self.meta["head_gmax"], 64), np.float16)}
        return b

    def _qkv(self, b, n):
        return torch.from_numpy(b["qkv"][2][:, :n]).permute(1, 0, 2, 3).reshape(n, -1).float()

    def start(self, h):
        """Fused model: the embeddings h [n <= rows, H] into this thread's residual stream on the card, and layer
        0's qkv. Returns qkv [n, Nqkv]: dot products times OUT_SCALE and the row's scale (the card applies it)."""
        return self._qkv(self.start_raw(h), h.shape[0])

    def start_raw(self, h):
        """`start`, returning this thread's buffers (b["qkv"][2]: the card's output as it lies)."""
        b, n = self._fused(), h.shape[0]
        assert n <= self.rows, n
        hb = b["h"][2]
        hb[n:] = 0
        hb[:n] = h.reshape(n, -1, 64).numpy()
        self._frun(f"start_g{b['g']}", [b["h"]], [] if self.hio else [b["qkv"]])
        if self.hio:
            self._move(b["qkv"], f"out{b['g']}", False)
        return b

    def layer(self, i, hi, lo):
        """Fused model: layer i from its attention output (hi / lo [n, K] int8 parts, its row scale irrelevant) to
        the next layer's qkv, as `start` returns it; the last layer's graph returns (the head's gmax [n, C, G, 64]
        as `head_gmax`, the final residual stream h [n, H])."""
        b, n = self._fused(), hi.shape[0]
        x = b["att"][2]
        x[0:2 * n:2] = hi.reshape(n, -1, 64).numpy()
        x[1:2 * n:2] = lo.reshape(n, -1, 64).numpy()
        x[2 * n:] = 0
        out = self.layer_raw(i, b, n)
        return self._qkv(b, n) if out is None else out

    def layer_raw(self, i, b, n):
        """`layer` with its input already in b["att"]; the next qkv is left in b["qkv"] (returns None)."""
        last = i + 1 == self.meta["layers"]
        g, outs = b["g"], [b["gmax"], b["h"]] if last else [b["qkv"]]
        if self.hio:
            self._move(b["att"], f"att{g}", True)
            self._frun(f"l{i}_g{g}", [], [])
            for o, name in zip(outs, (f"out{g}", f"B{g}")):
                self._move(o, name, False)
        else:
            self._frun(f"l{i}_g{g}", [b["att"]], outs)
        if last:
            return (torch.from_numpy(b["gmax"][2][:, :n]).permute(1, 0, 2, 3).float(),
                    torch.from_numpy(b["h"][2][:n]).reshape(n, -1).float())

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
            self._fill(x, xq, lo, a, n)
            with self.lock:
                self.inst._run_graph(graph=m if i is None else f"l{i}_{m}", inputs=[x], outputs=[o])
                self.calls += 1
            y = torch.from_numpy(o).view(C, P, R, N // C)[:, :, :n]  # [core, K part, row, the core's columns]
            y = (y[:, 0] if P == 1 else y.float().sum(1)).permute(1, 0, 2)
            out[a:a + n] = y.reshape(n, N)  # one pass: reorder and fp16 -> fp32
        return out


def f18(x, bits=11):
    """Round to the DPU's float18 (sign, exponent, `bits` mantissa bits) as float32."""
    mant, ex = torch.frexp(x)
    return torch.ldexp(torch.round(mant * 2.0**(bits + 1)) / 2.0**(bits + 1), ex)


def rms(x, g):
    return x * torch.rsqrt(x.pow(2).mean(-1, keepdim=True) + EPS) * g


def rot(x):
    h = x.shape[-1] // 2
    return torch.cat([-x[..., h:], x[..., :h]], -1)


class _Merge:
    """Hands one serving thread's sequences to another once the queue is empty and both fit one pass: a pass costs
    the card nearly the same whatever its rows. The threads share the KV cache, so only the bookkeeping moves."""

    def __init__(self, groups, rows):
        self.m = threading.Lock()
        self.rows = rows
        self.n = {g: None for g in range(groups)}  # serving thread -> its last known sequences (None: unknown)
        self.inbox = {g: {} for g in range(groups)}

    def offer(self, me, live):
        """Called by thread `me` between passes, the queue empty. Returns the sequences it goes on with, or None:
        it has none left, or gave them away (the thread ends)."""
        with self.m:
            live = {**live, **self.inbox[me]}
            self.inbox[me] = {}
            if live:
                for g, n in self.n.items():
                    if g != me and n is not None and n + len(live) <= self.rows:
                        self.inbox[g].update(live)
                        self.n[g] += len(live)
                        live = {}
                        break
            if not live:
                del self.n[me]
                return None
            self.n[me] = len(live)
            return live

    def fail(self):
        with self.m:  # nobody may hand anything to a dead thread
            self.n = {g: None for g in self.n}


class Hybrid:
    def __init__(self, packed, gemm, ctx=512, split=True):
        self.p, self.gemm, self.ctx, self.split = packed, gemm, ctx, split
        self.gemm_time = 0.0
        self.silu_luts = 0
        self.down_scale = None  # sim: down's input with these fixed per-layer scales (`_down_static`)
        self.l2_down = False  # sim: down's input quantized as an on-card MLP would (`_down_l2`)
        self.resid = None  # sim: the residual stream at the card DPU's float18 precision (`_resid`)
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
        self.head_t, self.head_lock = None, threading.Lock()  # `_head_t`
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
        self.native = None  # the native host half of a fused layer (`use_native`)

    def use_native(self, threads):
        """Run the host half of the fused layers in host_kernels.cpp, with `threads` workers shared by the serving
        threads (False if it cannot be built here: the torch code stays)."""
        import host_kernels

        if isinstance(self.gemm, CardGemm) and self.gemm.meta.get("fused"):
            self.native = host_kernels.load(threads)
        return self.native is not None

    def mlp_out(self, i, x):
        """down(silu(gate) * up) of the MLP input x [rows, H]: the whole MLP on the card when its model has it."""
        if getattr(self.gemm, "meta", {}).get("mlp"):
            t = time.perf_counter()
            sx = x.abs().amax(-1, keepdim=True).clamp_min(1e-8) / 127.0
            y = x / sx
            hi = torch.round(y)
            lo = y.sub_(hi).mul_(LO).round_()
            d = self.gemm.mlp(i, hi.to(torch.int8), lo.to(torch.int8), sx.reshape(-1)).mul_(self.s[i, "down"])
            self.gemm_time += time.perf_counter() - t
            return d
        return self.linear(i, "down", self.mlp_act(i, x))

    def mlp_act(self, i, x):
        """silu(gate) * up of the MLP input x [rows, H]: on the card when its model has the swiglu kernel."""
        if getattr(self.gemm, "meta", {}).get("swiglu"):
            t = time.perf_counter()
            sx = x.abs().amax(-1, keepdim=True).clamp_min(1e-8) / 127.0
            y = x / sx
            hi = torch.round(y)
            lo = y.sub_(hi).mul_(LO).round_()
            act = self.gemm.swiglu(i, hi.to(torch.int8), lo.to(torch.int8), sx.reshape(-1))
            self.gemm_time += time.perf_counter() - t
            return act
        return self.swiglu(self.linear(i, "gu", x))

    def swiglu(self, gu):
        """silu(gate) * up; with silu_luts > 0 SiLU is the card DPU's chained piecewise-linear table (the SDK's
        fit over [-6, 6], float18 rounding), to check an on-card MLP's accuracy on the host."""
        g, u = gu[:, :self.I], gu[:, self.I:]
        if not self.silu_luts:
            return torch.nn.functional.silu(g) * u
        sys.path.insert(0, os.path.expanduser("~/voyager-sdk/model_axscript"))
        from llm.luts import apply_chained_lut

        return apply_chained_lut(g, "silu", -6.0, 6.0, self.silu_luts) * u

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
        if m == "down" and self.l2_down and isinstance(self.gemm, SimGemm):
            return self._down_l2(i, x)
        if m == "down" and self.down_scale is not None and isinstance(self.gemm, SimGemm):
            return self._down_static(i, x)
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

    def _down_l2(self, i, x, parts=4):
        """down as an on-card MLP would run it (simulated): each core's K part of the SwiGLU output quantized
        per row with the scale sqrt(sum x^2) / 127 (no clipping since max |x| <= the L2 norm; one DPU add-reduce,
        no max), two int8 parts, after rounding x to float18 (the DPU's format)."""
        x = f18(x)
        W = self.gemm.w[i, "down"]
        K = x.shape[1] // parts
        y = 0
        for p in range(parts):
            xp = x[:, p * K:(p + 1) * K]
            sp = xp.pow(2).sum(-1, keepdim=True).sqrt().clamp_min(1e-30) / 127.0
            v = xp / sp
            hi = torch.round(v)
            lo = torch.round((v - hi) * LO)
            y = y + ((hi + lo / LO).double() @ W[p * K:(p + 1) * K].double()) * sp.double()
        return y.float() * self.s[i, "down"]

    def _down_static(self, i, x, parts=3):
        """down as an on-card MLP with a fixed per-layer input scale would run it (simulated): x rounded to float18,
        v = x / s (s: the layer's calibrated max / 127 times a margin, folded into up's column scales on the card),
        split into `parts` int8 parts (v = p0 + p1 / LO + p2 / LO^2, saturating like the DPU's int8 cast)."""
        s = self.down_scale[i]
        v = f18(x / s)
        acc = torch.zeros_like(v, dtype=torch.float64)
        for k in range(parts):
            q = torch.round(v).clamp(-128, 127)
            acc += q.double() / LO**k
            v = f18((v - q) * LO)
        return ((acc @ self.gemm.w[i, "down"].double()) * s).float() * self.s[i, "down"]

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
            d = self.mlp_out(i, x)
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
            h = h + rms(self.mlp_out(i, rms(h, self.n[i, "n_mlp"])),
                        self.n[i, "n_post_mlp"])
        return self.linear(None, "head", rms(h[torch.as_tensor(starts[1:] - 1)], self.norm))

    def step(self, segs, kv, as_ids=False):
        """One pass over mixed work: segs = [(slot, ids, start)], each slot's tokens ids at positions start ..
        start + len - 1 (a prompt chunk, or one decode token). Their rows are packed into one set of card GEMMs;
        attention runs the one-token segments batched over all slots and the longer ones a segment at a time.
        Returns the last position's logits of every segment, [len(segs), V]."""
        lens = [len(t) for _, t, _ in segs]
        ids = np.concatenate([np.asarray(t) for _, t, _ in segs])
        pos = torch.from_numpy(np.concatenate([np.arange(a, a + n) for (_, _, a), n in zip(segs, lens)]))
        h = torch.from_numpy(self.embed[ids].astype(np.float32))
        R = h.shape[0]
        qd, kd = self.nh * self.hd, self.nkv * self.hd
        g = self.nh // self.nkv
        starts = np.concatenate([[0], np.cumsum(lens)])
        if self.native:
            assert as_ids, "the fused model returns the head's gmax only"
            return self._step_native(segs, lens, starts, pos, h, kv)
        one = [j for j, n in enumerate(lens) if n == 1]
        rows1 = torch.as_tensor(starts[one], dtype=torch.long)
        slots1 = torch.as_tensor([segs[j][0] for j in one], dtype=torch.long)
        at1 = torch.as_tensor([segs[j][2] for j in one], dtype=torch.long)
        nslot = kv[0][0].shape[0]
        if one:
            S1 = int(at1.max()) + 1
            # the one-token rows attend over every slot (idle slots' queries are zero): slices of the cache as it
            # lies, no gathered copy; a slot attends its positions <= its token's
            lim = torch.full((nslot,), -1, dtype=torch.long)
            lim[slots1] = at1
            mask1 = torch.where(torch.arange(S1)[None] <= lim[:, None], 0.0, -math.inf)[:, None, None]
            mask1[lim < 0] = 0.0  # idle slots: anything finite
        fused = isinstance(self.gemm, CardGemm) and self.gemm.meta.get("fused")
        if fused:
            t0 = time.perf_counter()
            raw = self.gemm.start(h)
            self.gemm_time += time.perf_counter() - t0
        hc = f18(h)  # with resid: the card's view of h (`_resid`)
        for i in range(self.p.L):
            t0 = time.perf_counter()
            if fused:  # the card's qkv (raw dot products) of the residual stream it keeps
                qkv = raw.mul_(self.s[i, "qkv"] / OUT_SCALE)
            else:
                hc = hc if self.resid else h
                qkv = self.linear(i, "qkv", rms(hc, self.n[i, "n_attn"]))
            t0 = time.perf_counter()
            q = rms(qkv[:, :qd].reshape(R, self.nh, self.hd), self.n[i, "n_q"])
            k = rms(qkv[:, qd:qd + kd].reshape(R, self.nkv, self.hd), self.n[i, "n_k"])
            v = qkv[:, qd + kd:].reshape(R, self.nkv, self.hd)
            cos, sin = self.rope[self.full[i]]
            cs, sn = cos[pos][:, None], sin[pos][:, None]
            q, k = q * cs + rot(q) * sn, k * cs + rot(k) * sn
            t0 = self._t("qk norm+rope", t0)
            K, V = kv[i]
            att = torch.empty(R, qd)
            if one:
                K[slots1, :, at1] = k[rows1]
                V[slots1, :, at1] = v[rows1]
                qa = torch.zeros(nslot, self.nkv, g, self.hd)
                qa[slots1] = q[rows1].reshape(-1, self.nkv, g, self.hd) * (1.0 / math.sqrt(self.hd))
                sc = torch.matmul(qa, K[:, :, :S1].transpose(-1, -2)) + mask1  # [slot, nkv, g, S]
                att[rows1] = torch.matmul(torch.softmax(sc, -1), V[:, :, :S1]).reshape(nslot, qd)[slots1]
            for j, ((b, _, a0), n) in enumerate(zip(segs, lens)):
                if n == 1:
                    continue
                r0 = starts[j]
                K[b, :, a0:a0 + n], V[b, :, a0:a0 + n] = k[r0:r0 + n].transpose(0, 1), v[r0:r0 + n].transpose(0, 1)
                qq = q[r0:r0 + n].reshape(n, self.nkv, g, self.hd).permute(1, 2, 0, 3)  # [nkv, g, T, hd]
                mask = torch.full((n, a0 + n), -math.inf).triu(a0 + 1)
                sc = qq @ K[b, :, None, :a0 + n].transpose(-1, -2) / math.sqrt(self.hd) + mask
                att[r0:r0 + n] = (torch.softmax(sc, -1) @ V[b, :, None, :a0 + n]).permute(2, 0, 1, 3).reshape(n, qd)
            t0 = self._t("attention", t0)
            if fused:  # o, the norms, the MLP and the next qkv (or the head) on the card
                sa = att.abs().amax(-1, keepdim=True).clamp_min(1e-8) / 127.0
                y = att / sa
                hi = torch.round(y)
                lo = y.sub_(hi).mul_(LO).round_()
                t0 = self._t("quantize", t0)
                out = self.gemm.layer(i, hi.to(torch.int8), lo.to(torch.int8))
                self.gemm_time += time.perf_counter() - t0
                self._t("card", t0)
                if i + 1 < self.p.L:
                    raw = out
                continue
            if self.resid:
                h, hc = self._resid(i, h, hc, att)
                continue
            h = h + rms(self.linear(i, "o", att), self.n[i, "n_post_attn"])
            t0 = time.perf_counter()
            d = self.mlp_out(i, rms(h, self.n[i, "n_mlp"]))
            t0 = self._t("mlp", t0)
            h = h + rms(d, self.n[i, "n_post_mlp"])
        lr = torch.as_tensor(starts[1:] - 1)
        if fused:
            gm, h = out
            assert as_ids, "the fused model returns the head's gmax only"
            return self.head_pick(gm[lr], rms(h[lr], self.norm))
        last = rms(h[lr], self.norm)
        return self.head_ids(last) if as_ids else self.linear(None, "head", last)

    def _step_native(self, segs, lens, starts, pos, h, kv):
        """`step` on the fused model with host_kernels.cpp between the card calls: it reads the card's qkv buffer
        and writes o's input buffer in place. kv: `new_cache_native`'s (K, V) per layer."""
        import ctypes

        import host_kernels

        gemm = self.gemm
        n = h.shape[0]
        slot = np.concatenate([np.full(m, b, np.int32) for (b, _, _), m in zip(segs, lens)])
        pos = pos.numpy().astype(np.int32)
        t0 = time.perf_counter()
        b = gemm.start_raw(h)
        t0 = self._t("card", t0)
        ptr = lambda x: x.ctypes.data
        for i in range(self.p.L):
            cos, sin = self.rope[self.full[i]]
            scale, nq, nk = self._native_const(i)
            K, V = kv[i]
            a = host_kernels.AttArgs(
                ptr(b["qkv"][2]), ptr(scale), ptr(nq), ptr(nk), cos.data_ptr(), sin.data_ptr(), ptr(K), ptr(V),
                ptr(slot), ptr(pos), ptr(b["att"][2]), n, gemm.rows, gemm.cores, self.nh, self.nkv, self.hd, self.ctx,
                LO)
            self.native.hk_attention(ctypes.byref(a))
            t0 = self._t("attention", t0)
            out = gemm.layer_raw(i, b, n)
            t0 = self._t("card", t0)
        gm, h = out
        lr = torch.as_tensor(starts[1:] - 1)
        return self.head_pick(gm[lr], rms(h[lr], self.norm))

    def _native_const(self, i):
        c = self.__dict__.setdefault("_consts", {})
        if i not in c:
            c[i] = tuple(np.ascontiguousarray(x.reshape(-1).numpy())
                         for x in (self.s[i, "qkv"] / OUT_SCALE, self.n[i, "n_q"], self.n[i, "n_k"]))
        return c[i]

    def _resid(self, i, h, hc, att):
        """o, both norms and residual adds and the MLP of layer i as one fused card call would run them (simulated):
        the card adds in float18 (its sums, the norms' outputs). resid "card": the residual stream lives on the card
        (h is float18 throughout); "host": the host keeps h exact, sends it as float16 each call and adds the card's
        two (float16) deltas. Returns the host's h and the card's view of it (the next qkv's input)."""
        hc = f18(h) if self.resid == "host" else hc
        da = f18(rms(self.linear(i, "o", att), self.n[i, "n_post_attn"]))
        x = f18(hc + da)
        dm = f18(rms(self.mlp_out(i, f18(rms(x, self.n[i, "n_mlp"]))), self.n[i, "n_post_mlp"]))
        x = f18(x + dm)
        return (x, x) if self.resid == "card" else (h + da + dm, x)

    def head_ids(self, x):
        """Greedy next ids of the final hidden rows x [n, H]: the argmax of the LM head's logits."""
        if not (isinstance(self.gemm, CardGemm) and self.gemm.meta.get("head_gmax")):
            return self.linear(None, "head", x).argmax(-1)
        return self.head_argmax(x)

    def _head_t(self):
        """The LM head's int8 weights as [V, K] (a column's weights contiguous), cached as head.qT.npy."""
        with self.head_lock:
            if self.head_t is None:
                path = os.path.join(self.p.d, "head.qT.npy")
                if not os.path.exists(path):
                    np.save(path + ".tmp.npy", np.ascontiguousarray(self.p.np("head.q").T))
                    os.replace(path + ".tmp.npy", path)
                self.head_t = np.load(path, mmap_mode="r")
        return self.head_t

    def head_argmax(self, x, tol=4e-3, most=4):
        """The card returns each lane's largest logit over groups of GB column blocks (`CardGemm.head_gmax`); the
        host recomputes the GB columns of a row's best (core, group, lane) entries (up to `most`, those within tol
        of the largest, relative: the card rounds through fp16) from x and takes the argmax."""
        t = time.perf_counter()
        sx = x.abs().amax(-1, keepdim=True).clamp_min(1e-8) / 127.0
        y = x / sx
        hi = torch.round(y)
        lo = (y - hi).mul_(LO).round_()
        t0 = self._t("quantize", t)
        gm = self.gemm.head_gmax(hi.to(torch.int8), lo.to(torch.int8))
        self.gemm_time += time.perf_counter() - t0
        return self.head_pick(gm, x, tol, most)

    def head_pick(self, gm, x, tol=4e-3, most=4):
        """The argmax of x's logits from the card's gmax (`head_argmax`)."""
        t0 = time.perf_counter()
        n, C, G, _ = gm.shape
        GB = self.gemm.meta["head_gmax"]
        Nc = self.gemm.meta["shapes"]["head"][1] // C
        flat = gm.reshape(n, -1)
        top, idx = flat.topk(most, -1)
        WT, s = self._head_t(), self.s[None, "head"].reshape(-1)
        ids = torch.empty(n, dtype=torch.long)
        blk = torch.arange(GB) * 64
        if self.native:
            keep = (top >= top[:, :1] - tol * top[:, :1].abs()).numpy()  # [n, most]
            e = idx.numpy()
            cols = (e // (G * 64) * Nc + e // 64 % G * GB * 64 + e % 64)[..., None] + blk.numpy()  # [n, most, GB]
            at = np.concatenate([[0], np.cumsum(keep.sum(1) * GB)]).astype(np.int64)
            cols = np.ascontiguousarray(cols[keep].reshape(-1).astype(np.int64))
            x, s = np.ascontiguousarray(x.numpy()), s.numpy()
            self.native.hk_rescore(WT.ctypes.data, s.ctypes.data, x.ctypes.data, n, x.shape[1], cols.ctypes.data,
                                   at.ctypes.data, ids.data_ptr())
            self._t("head argmax", t0)
            return ids
        for r in range(n):
            e = idx[r][top[r] >= top[r, 0] - tol * top[r, 0].abs()]
            c, g, ln = e // (G * 64), e // 64 % G, e % 64
            cols = (c * Nc + g * GB * 64 + ln)[:, None] + blk  # [entries, GB]
            cols = cols.reshape(-1).numpy()
            logit = torch.from_numpy(WT[cols].astype(np.float32)) @ x[r] * s[cols]
            ids[r] = int(cols[int(logit.argmax())])
        self._t("head argmax", t0)
        return ids

    def serve(self, prompts, max_new, slots, rows, groups=1):
        """Greedy translation of all prompts with continuous batching: `slots` sequences in flight (KV caches);
        every pass carries `rows` rows (one card GEMM chunk): first a token for every decoding sequence, the rest
        prompt tokens, a waiting prompt taking a free slot as one ends. max_new: a prompt's limit (int or list).
        groups > 1: that many groups of slots / groups sequences, each a thread with passes of its own.
        Returns the new ids per prompt, cut after the stop token."""
        if isinstance(max_new, int):
            max_new = [max_new] * len(prompts)
        outs = [[] for _ in prompts]
        # the longest prompts first: a translation's length follows its source's, so the queue's end is short ones
        # and the last passes are not left to a few long stragglers
        waiting = sorted(range(len(prompts)), key=lambda w: len(prompts[w]))
        self.passes = self.rows_used = 0
        # the tokens all prompts start with (the chat template) are run once a group, not once a prompt
        pre = os.path.commonprefix([list(p[:-1]) for p in prompts]) if len(prompts) > groups else []
        S = slots // groups
        if self.native:  # one cache for all groups: a group's sequences can move to another (`_Merge`)
            kv = self.new_cache_native(S * groups)
            caches = [kv] * groups
            free = [list(range(g * S, (g + 1) * S))[::-1] for g in range(groups)]
        else:
            caches = [None] * groups  # its thread makes it
            free = [list(range(S))[::-1] for _ in range(groups)]
        merge = _Merge(groups, rows) if self.native and groups > 1 else None
        args = [(prompts, max_new, rows, waiting, outs, caches[g] or S, free[g], pre, merge, g) for g in range(groups)]
        if groups == 1:
            self._serve(*args[0])
            return outs
        # groups of sequences served by threads of their own off the one queue: while one group's GEMM is on the
        # card, the others do their host work (the card runs one graph at a time, `CardGemm.lock`)
        errs = []

        def run(a):
            try:
                with torch.no_grad():
                    self._serve(*a)
            except BaseException as e:  # a thread's failure fails the run (not some prompts quietly unserved)
                errs.append(e)
                if merge:
                    merge.fail()
                raise

        ts = [threading.Thread(target=run, args=(a,)) for a in args]
        for t in ts:
            t.start()
        for t in ts:
            t.join()
        if errs:
            raise RuntimeError("a serving thread failed") from errs[0]
        return outs

    def _serve(self, prompts, max_new, rows, waiting, outs, kv, free, pre, merge, me):
        if isinstance(kv, int):
            kv = self.new_cache(kv)
        np0 = len(pre)
        if np0:
            for a in range(0, np0, rows):
                self.step([(free[0], pre[a:a + rows], a)], kv, as_ids=True)
            for K, V in kv:
                for b in free[1:]:
                    K[b, :, :np0], V[b, :, :np0] = K[free[0], :, :np0], V[free[0], :, :np0]
        live = {}  # slot -> [prompt index, tokens fed so far, tokens left to prefill]
        while True:
            if merge and not waiting:  # the queue is empty: two groups that fit one pass become one
                got = merge.offer(me, live)
                if got is None:
                    return
                live = got
            if not live:
                try:
                    b, w = free.pop(), waiting.pop()
                except IndexError:
                    if merge:
                        continue  # the queue ran dry just now: leave through `merge`
                    return
                live[b] = [w, np0, len(prompts[w]) - np0]
            segs = []
            for b, st in live.items():
                if not st[2]:
                    segs.append((b, [outs[st[0]][-1]], st[1]))
            room = rows - len(segs)
            for b, st in list(live.items()) + [(None, None)] * len(waiting):
                if room <= 0:
                    break
                if st is None:  # admit a waiting prompt
                    if not free:
                        break
                    try:
                        w = waiting.pop()  # atomic: the queue may be shared with other threads
                    except IndexError:
                        break
                    b = free.pop()
                    st = live[b] = [w, np0, len(prompts[w]) - np0]
                if st[2]:
                    n = min(room, st[2])
                    segs.append((b, prompts[st[0]][st[1]:st[1] + n], st[1]))
                    room -= n
            nxt = self.step(segs, kv, as_ids=True)
            with self.head_lock:
                self.passes += 1
                self.rows_used += sum(len(t) for _, t, _ in segs)
            for (b, t, a), tok in zip(segs, nxt.tolist()):
                st = live[b]
                st[1] += len(t)
                if st[2]:
                    st[2] -= len(t)
                    if st[2]:
                        continue  # mid-prompt: its logits are not needed
                o = outs[st[0]]
                o.append(tok)
                if tok in STOP or len(o) >= max_new[st[0]] or st[1] + 1 >= self.ctx:
                    del live[b]
                    free.append(b)

    def new_cache_native(self, B):
        """host_kernels.cpp's caches: (K, V) per layer, fp16 (half the memory traffic; the card's qkv is fp16)."""
        return [tuple(np.zeros((B, self.nkv, self.ctx, self.hd), np.float16) for _ in "KV") for _ in range(self.p.L)]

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


def calib(packed_dir, ids_path, out, margin=2.0, tokens=4096):
    """Fixed per-layer scales of the MLP's act for `card_build.py --mlp`: the largest |silu(gate) * up| of each
    layer over prompts cut from the calibration token ids (e.g. plamo3_gptq.py's), times margin, over 127."""
    p = Packed(packed_dir)
    model = Hybrid(p, SimGemm(p))
    mx = [0.0] * p.L
    calls = [0]
    swiglu = model.swiglu

    def record(gu):
        a = swiglu(gu)
        i = calls[0] % p.L  # the layers' MLPs run in order
        calls[0] += 1
        mx[i] = max(mx[i], float(a.abs().max()))
        return a
    model.swiglu = record
    ids = np.load(ids_path)
    prompts = [ids[k:k + 256].tolist() for k in range(0, min(tokens, len(ids)), 256)]
    with torch.no_grad():
        model.serve(prompts, 1, 16, 256)
    json.dump([v * margin / 127.0 for v in mx], open(out, "w"))
    print("act max per layer:", [round(v, 1) for v in mx])


def report(data, outs, dt, model, label):
    """Agreement of outs with the references of data (the first len(outs) rows), and the speed."""
    same = agree = total = 0
    for r, out in zip(data, outs):
        ref = r["ref"]
        out = out[:len(ref)]
        k = next((i for i, (u, v) in enumerate(zip(out, ref)) if u != v), min(len(out), len(ref)))
        same += out == ref
        agree += k
        total += len(ref)
    ntok = sum(len(o) for o in outs)
    print("host:", {k: round(v, 1) for k, v in sorted(model.prof.items(), key=lambda kv: -kv[1])}, flush=True)
    print(f"{label}: {same} identical, {agree}/{total} tokens before the first difference; "
          f"{ntok} tokens in {dt:.1f}s ({ntok / dt:.1f} tok/s, GEMMs {model.gemm_time:.1f}s)", flush=True)


def sim(packed_dir, eval_path, batch, mode="w8a16", ckpt=None, card=None, mant_bits=None, rows=0, groups=1, ctx=512,
        silu_luts=0, l2_down=False, down_scale=None, resid=None, workers=-1, dump=None):
    """batch: sequences decoded together; rows: continuous batching (`Hybrid.serve`) with this many rows a pass
    (0: batches of `batch` prompts, each prefilled then decoded to its longest reference)."""
    p = Packed(packed_dir)
    if card:
        gemm = CardGemm(card)
    else:
        gemm = SimGemm(p, mant_bits) if mode.startswith("w8a") else FloatGemm(p, mode, ckpt)
    model = Hybrid(p, gemm, ctx=ctx, split=mode != "w8a8")
    model.silu_luts = silu_luts
    model.l2_down = l2_down
    model.resid = resid
    if card and workers >= 0:
        model.use_native(workers)
    if down_scale:
        model.down_scale = json.load(open(down_scale))
    data = [json.loads(line) for line in open(eval_path)]
    t = time.time()
    if rows:
        with torch.no_grad():
            outs = model.serve([r["ids"] for r in data], [len(r["ref"]) for r in data], batch, rows, groups)
        report(data, outs, time.time() - t, model, f"{len(data)} rows")
        if dump:
            json.dump(outs, open(dump, "w"))
        print(f"{model.passes} passes, {model.rows_used / model.passes:.1f} of {rows} rows used a pass")
        return
    outs = []
    for a in range(0, len(data), batch):
        chunk = data[a:a + batch]
        with torch.no_grad():
            outs += model.generate([r["ids"] for r in chunk], max(len(r["ref"]) for r in chunk))
        report(data, outs, time.time() - t, model, f"{len(outs)} rows")


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("cmd", choices=["pack", "pack-gptq", "sim", "run", "calib"])
    ap.add_argument("a")
    ap.add_argument("b")
    ap.add_argument("--batch", type=int, default=8)
    ap.add_argument("--mode", default="w8a16", choices=["w8a16", "w8a8", "w8", "exact"])
    ap.add_argument("--checkpoint", help="for --mode exact")
    ap.add_argument("--gptq", help="pack-gptq: plamo3_gptq.py output (int8, per channel)")
    ap.add_argument("--out", help="calib: the act scales json to write")
    ap.add_argument("--card", help="run: card_build.py's .axm")
    ap.add_argument("--mant-bits", type=int, help="sim: round GEMM outputs to this many mantissa bits")
    ap.add_argument("--rows", type=int, default=0,
                    help="continuous batching, this many rows a pass (the card model's rows), --batch sequences")
    ap.add_argument("--silu-luts", type=int, default=0, help="sim: SiLU as the card's chained LUT of this many tables")
    ap.add_argument("--l2-down", action="store_true", help="sim: down's input quantized as on the card (L2 scale)")
    ap.add_argument("--down-scale", help="sim: down's input at fixed per-layer scales (json list, `calib`)")
    ap.add_argument("--resid", choices=["card", "host"], help="sim: the residual stream as a fused card layer has it")
    ap.add_argument("--ctx", type=int, default=512, help="KV cache positions a sequence")
    ap.add_argument("--groups", type=int, default=1, help="--rows: the sequences in this many groups, one a thread")
    ap.add_argument("--threads", type=int,
                    help="torch's threads, each group's thread this many (run: default (cores - 1) / groups)")
    ap.add_argument("--workers", type=int, default=2,
                    help="run, a fused card: host_kernels.cpp worker threads beside the serving threads (-1: the torch code). "
                    "More than the card wait needs slows the card calls down (h8, 5 cores: 3 lose 10%%)")
    ap.add_argument("--dump", help="--rows: write the generated ids here (json)")
    a = ap.parse_args()
    if a.threads is None and a.cmd == "run":  # a core for the card's runtime, the rest split over the groups:
        a.threads = max(1, ((os.cpu_count() or 2) - 1) // a.groups)  # oversubscribed, the card calls slow down
    if a.threads:
        torch.set_num_threads(a.threads)
    # a card call releases the GIL, and takes it back on return: within the default 5 ms switch interval of a busy
    # host thread, which adds ~2.5 ms to a 6.6 ms layer call
    sys.setswitchinterval(2e-4)
    if a.cmd == "pack":
        pack(a.a, a.b)
    elif a.cmd == "pack-gptq":
        pack_gptq(a.a, a.gptq, a.b)
    elif a.cmd == "calib":
        calib(a.a, a.b, a.out)
    else:
        sim(a.a, a.b, a.batch, a.mode, a.checkpoint, a.card if a.cmd == "run" else None, a.mant_bits,
            a.rows, a.groups, a.ctx, a.silu_luts,
            a.l2_down, a.down_scale, a.resid, a.workers, a.dump)


if __name__ == "__main__":
    main()
